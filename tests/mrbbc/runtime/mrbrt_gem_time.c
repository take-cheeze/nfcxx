/* mrbrt_gem_time.c: the builtins of mruby-time (Time), a part of the runtime (mrbrt_internal.h). mrbrt.c #includes it;
 * with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build without the gem leaves out. */
#include "mrbrt_internal.h"

/* ---- Time ----
 * A Time (the tag MRBBC_TIME, the class Time) is its instant and its zone mode, following CRuby 4.0's time.c and strftime.c.
 * The instant is whole seconds since the Epoch (floored) and a fraction: an exact count of nanoseconds (TF_NS: Integer
 * seconds and subseconds), a Float's exact fraction when it is not a whole number of nanoseconds (TF_DY: the double, a
 * dyadic rational, whose nanoseconds are floored exactly), or an approximation of a sum of the two (TF_AP: CRuby's exact
 * Rational has no double; its inspect and its digits past the ninth are NotImplementedError). The zone mode is UTC, a fixed
 * offset (Time.at(x, in: "+09:00"), getlocal("+09:00"): no zone name), or local: the C library's localtime_r and mktime
 * in the process's TZ, the offset and the zone abbreviation read for each instant. Calendar fields of UTC and fixed-offset
 * times are proleptic Gregorian over 64-bit days (days_from_civil). subsec and to_r are Rationals, and a Rational argument is its
 * nanoseconds, or an approximation when they are not whole. */
enum { TM_LOCAL = 0, TM_UTC = 1, TM_FIXED = 2 };
enum { TF_NS = 0, TF_DY = 1, TF_AP = 2 };
typedef struct TV { int64_t sec; int32_t nsec; int kind; double fd; } TV;
typedef struct MTime { TV v; int32_t off; int mode; } MTime;
typedef struct TFields {
  int64_t year;
  int mon, mday, hour, min, sec, wday, yday, isdst;
  long off;
  int zone_kind; /* 0: no zone (nil), 1: "UTC", 2: the local abbreviation in zone */
  char zone[64];
} TFields;

static MTime *time_of(const MV *v) { return (MTime *)ptr_of(v); }
RT_SHARED int time_class_p(const MV *v) { return tag_of(v) == MRBBC_CLS && cls_of(v) == builtin_cls(BC_TIME); }

static int64_t t_fdiv(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }
static int64_t t_fmod(int64_t a, int64_t b) { return a - t_fdiv(a, b) * b; }

static int64_t days_from_civil(int64_t y, int m, int d) {
  int64_t era, yoe, doy, doe;
  y -= m <= 2;
  era = t_fdiv(y, 400);
  yoe = y - era * 400;
  doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}
static void civil_from_days(int64_t z, int64_t *y, int *m, int *d) {
  int64_t era, doe, yoe, doy, mp;
  z += 719468;
  era = t_fdiv(z, 146097);
  doe = z - era * 146097;
  yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  mp = (5 * doy + 2) / 153;
  *d = (int)(doy - (153 * mp + 2) / 5 + 1);
  *m = (int)(mp < 10 ? mp + 3 : mp - 9);
  *y = yoe + era * 400 + (*m <= 2);
}
/* the three bytes of s equal t's, ignoring the ASCII case */
static int t_casecmp3(const char *s, const char *t) {
  int i;
  for (i = 0; i < 3; i++)
    if (tolower((unsigned char)s[i]) != tolower((unsigned char)t[i])) return 0;
  return 1;
}
static int t_leap(int64_t y) { return (t_fmod(y, 4) == 0 && t_fmod(y, 100) != 0) || t_fmod(y, 400) == 0; }

/* the fields of the local second ls (the instant plus the offset) */
static void tfields_of_local(TFields *f, int64_t ls) {
  int64_t days = t_fdiv(ls, 86400), rem = ls - days * 86400;
  civil_from_days(days, &f->year, &f->mon, &f->mday);
  f->hour = (int)(rem / 3600);
  f->min = (int)(rem / 60 % 60);
  f->sec = (int)(rem % 60);
  f->wday = (int)t_fmod(days + 4, 7);
  f->yday = (int)(days - days_from_civil(f->year, 1, 1) + 1);
}

/* the local time of sec in the process's zone: its offset, DST flag and abbreviation (ArgumentError past time_t) */
static void local_tm(int64_t sec, struct tm *tm) {
  time_t tt = (time_t)sec;
  if ((int64_t)tt != sec || localtime_r(&tt, tm) == NULL) mrbbc_raise("ArgumentError", "time out of range");
}
static long local_offset_of(const struct tm *tm, int64_t sec) {
  return (long)(days_from_civil((int64_t)tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday) * 86400 + tm->tm_hour * 3600 +
                tm->tm_min * 60 + tm->tm_sec - sec);
}

static void time_fields(const MTime *t, TFields *f) {
  memset(f, 0, sizeof *f);
  if (t->mode == TM_LOCAL) {
    struct tm tm;
    local_tm(t->v.sec, &tm);
    f->off = local_offset_of(&tm, t->v.sec);
    f->isdst = tm.tm_isdst > 0;
    f->zone_kind = 2;
    if (strftime(f->zone, sizeof f->zone, "%Z", &tm) == 0) f->zone[0] = 0;
  } else if (t->mode == TM_UTC) {
    f->zone_kind = 1;
    strcpy(f->zone, "UTC");
  } else {
    f->off = t->off;
  }
  tfields_of_local(f, t->v.sec + f->off);
}

/* ---- the instant: exact nanoseconds, a Float's dyadic fraction, or an approximation ---- */
/* floor(m * 10^9 / 2^k) for an odd m < 2^53 and k > 9 */
static int32_t dy_nsec(uint64_t m, int k) {
  uint64_t mh = m >> 32, ml = m & 0xffffffffu, a = mh * 1953125u, b = ml * 1953125u, h = a + (b >> 32), bl = b & 0xffffffffu;
  int s = k - 9;
  if (s >= 32) return s - 32 >= 64 ? 0 : (int32_t)(h >> (s - 32));
  return (int32_t)((h << (32 - s)) + (bl >> s));
}
/* the odd numerator and the power of two of a fraction fd in (0, 1) */
static void dy_parts(double fd, uint64_t *m, int *k) {
  int e;
  double f = frexp(fd, &e);
  *m = (uint64_t)ldexp(f, 53);
  *k = 53 - e;
  while (*k > 0 && (*m & 1) == 0) { *m >>= 1; (*k)--; }
}
/* sec + fd exactly, fd in [0, 1) */
static TV tv_frac(int64_t sec, double fd) {
  TV r;
  uint64_t m;
  int k;
  r.sec = sec;
  r.fd = fd;
  r.kind = TF_NS;
  r.nsec = 0;
  if (fd == 0) return r;
  dy_parts(fd, &m, &k);
  if (k <= 9) {
    r.nsec = (int32_t)((m * 1953125u) << (9 - k));
  } else {
    r.kind = TF_DY;
    r.nsec = dy_nsec(m, k);
  }
  return r;
}
static TV tv_ns(int64_t sec, int64_t nsec) {
  TV r;
  r.sec = sec + t_fdiv(nsec, 1000000000);
  r.nsec = (int32_t)t_fmod(nsec, 1000000000);
  r.kind = TF_NS;
  r.fd = r.nsec / 1e9;
  return r;
}
static TV tv_approx(int64_t sec, double fd) {
  TV r;
  if (fd >= 1.0) { sec++; fd -= 1.0; }
  if (fd < 0.0) { sec--; fd += 1.0; }
  r.sec = sec;
  r.fd = fd;
  r.kind = TF_AP;
  r.nsec = (int32_t)floor(fd * 1e9);
  if (r.nsec > 999999999) r.nsec = 999999999;
  if (r.nsec < 0) r.nsec = 0;
  return r;
}
static double tv_fd(const TV *v) { return v->kind == TF_NS ? v->nsec / 1e9 : v->fd; }

static void tv_range_fail(void) __attribute__((noreturn));
static void tv_range_fail(void) { mrbbc_raise("RangeError", "time out of range"); }

static TV tv_of_double(double x) {
  double fl;
  if (isnan(x)) mrbbc_raise("FloatDomainError", "NaN");
  if (isinf(x)) mrbbc_raise("FloatDomainError", x > 0 ? "Infinity" : "-Infinity");
  fl = floor(x);
  if (!(fl >= -9.2e18 && fl < 9.2e18)) tv_range_fail();
  if (x >= 0 || x <= -1) return tv_frac((int64_t)fl, x - fl);
  {
    double fd = x + 1.0; /* -1 < x < 0: exact when fd - 1 gives x back */
    if (fd < 1.0 && fd - 1.0 == x) return tv_frac(-1, fd);
    return tv_approx(-1, fd);
  }
}

/* a Rational of units of SCALE nanoseconds as an instant */
static int tv_of_ratio(const MV *v, int64_t scale, TV *out) {
  int64_t sec = 0;
  int32_t nsec = 0;
  double rest = 0;
  const int k = time_of_ratio(v, scale, &sec, &nsec, &rest);
  if (k == 0) return 0;
  if (k < 0) tv_range_fail();
  *out = tv_ns(sec, nsec);
  if (k == 2) {
    *out = tv_approx(sec, (nsec + rest) / 1e9);
    out->sec = sec;
    out->nsec = nsec;
  }
  return 1;
}

/* num_exact: an Integer, a Float or a Rational as an instant (CRuby's TypeError for anything else) */
static TV tv_of_num(const MV *v) {
  char msg[160];
  TV ratio;
  switch (tag_of(v)) {
    case MRBBC_INT: return tv_ns(int_of(v), 0);
    case MRBBC_FLT: return tv_of_double(flt_of(v));
    case MRBBC_BIG: mrbbc_raise("NotImplementedError", "a Time past 64-bit seconds is not lowered yet");
    default:
      if (tv_of_ratio(v, 1000000000, &ratio)) return ratio;
      break;
  }
  snprintf(msg, sizeof msg, "can't convert %s into an exact number", class_name(v));
  mrbbc_raise("TypeError", msg);
}

static int64_t tv_add_sec(int64_t a, int64_t b) {
  int64_t r;
  if (__builtin_add_overflow(a, b, &r)) tv_range_fail();
  return r;
}
static TV tv_add(TV a, TV b) {
  int64_t sec = tv_add_sec(a.sec, b.sec);
  if (a.kind == TF_NS && b.kind == TF_NS) return tv_ns(sec, (int64_t)a.nsec + b.nsec);
  if (a.kind == TF_NS && a.nsec == 0) { b.sec = sec; return b; }
  if (b.kind == TF_NS && b.nsec == 0) { a.sec = sec; return a; }
  if (a.kind == TF_DY && b.kind == TF_DY) {
    double s = a.fd + b.fd, err = a.fd >= b.fd ? b.fd - (s - a.fd) : a.fd - (s - b.fd);
    if (err == 0) return s >= 1.0 ? tv_frac(tv_add_sec(sec, 1), s - 1.0) : tv_frac(sec, s);
  }
  {
    TV r = tv_approx(sec, tv_fd(&a) + tv_fd(&b));
    int64_t ns = (int64_t)a.nsec + b.nsec;
    if (r.sec == sec + (ns >= 1000000000)) r.nsec = (int32_t)(ns % 1000000000);
    return r;
  }
}
static TV tv_neg(TV a) {
  if (a.sec == INT64_MIN) tv_range_fail();
  if (a.kind == TF_NS) return a.nsec == 0 ? tv_ns(-a.sec, 0) : tv_ns(-a.sec - 1, 1000000000 - a.nsec);
  {
    double r = 1.0 - a.fd;
    if (a.kind == TF_DY && 1.0 - r == a.fd) return tv_frac(-a.sec - 1, r);
    {
      TV t = tv_approx(-a.sec - 1, r);
      t.nsec = 999999999 - a.nsec;
      return t;
    }
  }
}
/* -1, 0 or 1: the exact order where it is known (an inexact fraction past the nanoseconds is above an exact one) */
static int tv_cmp(const TV *a, const TV *b) {
  if (a->sec != b->sec) return a->sec < b->sec ? -1 : 1;
  if (a->nsec != b->nsec) return a->nsec < b->nsec ? -1 : 1;
  if (a->kind == TF_NS && b->kind == TF_NS) return 0;
  if (a->kind == TF_NS) return -1;
  if (b->kind == TF_NS) return 1;
  return a->fd < b->fd ? -1 : a->fd > b->fd;
}
/* the instant as a Float (CRuby's rb_time_unmagnify_to_float: the nanoseconds as a double over 1e9) */
static double tv_to_f(const TV *v) {
  int64_t ns;
  if (v->kind == TF_NS && !__builtin_mul_overflow(v->sec, (int64_t)1000000000, &ns) &&
      !__builtin_add_overflow(ns, (int64_t)v->nsec, &ns)) {
    if (ns % 1000000000 == 0) return (double)(ns / 1000000000);
    return (double)ns / 1e9;
  }
  return (double)v->sec + tv_fd(v);
}

static MV time_value(TV v, int mode, int32_t off) {
  MTime *t = gc_alloc(GC_TIME, sizeof *t);
  t->v = v;
  t->mode = mode;
  t->off = mode == TM_FIXED ? off : 0;
  return ptr_value(MRBBC_TIME, t);
}

#if MRBBC_LIBUV
/* a local Time of whole seconds and nanoseconds (File.mtime's, File::Stat's) */
RT_SHARED MV time_from_ns(int64_t sec, int32_t nsec) { return time_value(tv_ns(sec, nsec), TM_LOCAL, 0); }

static TV time_now_tv(void);
/* File.utime's time argument in seconds (see its declaration in the File section) */
RT_SHARED double time_arg_seconds(const MV *v) {
  char msg[160];
  TV now;
  switch (tag_of(v)) {
    case MRBBC_TIME: return tv_to_f(&time_of(v)->v);
    case MRBBC_INT: return (double)int_of(v);
    case MRBBC_FLT: return flt_of(v);
    case MRBBC_NIL: now = time_now_tv(); return tv_to_f(&now);
    default:
      snprintf(msg, sizeof msg, "can't convert %s into time", class_name(v));
      mrbbc_raise("TypeError", msg);
  }
  return 0;
}
#endif

/* ---- zones: utc_offset_arg ---- */
/* 1: UTC, 2: the offset *off, 0: not an offset (a String CRuby would look up as a zone name) */
static int utc_offset_str(const char *s, long len, long *off) {
  long n = 0;
  const char *min = NULL, *sec = NULL;
  switch (len) {
    case 1:
      if (s[0] == 'Z') return 1;
      if (s[0] >= 'A' && s[0] <= 'I') n = s[0] - 'A' + 1;
      else if (s[0] >= 'K' && s[0] <= 'M') n = s[0] - 'A';
      else if (s[0] >= 'N' && s[0] <= 'Y') n = 'M' - s[0];
      else return 0;
      *off = n * 3600;
      return 2;
    case 3:
      if (t_casecmp3(s, "UTC")) return 1;
      break;
    case 7: sec = s + 5; /* fallthrough */
    case 5: min = s + 3; break;
    case 9:
      if (s[6] != ':') return 0;
      sec = s + 7;
      /* fallthrough */
    case 6:
      if (s[3] != ':') return 0;
      min = s + 4;
      break;
    default: return 0;
  }
  if (sec) {
    if (sec == s + 7 && sec[-1] != ':') return 0;
    if (!isdigit((unsigned char)sec[0]) || !isdigit((unsigned char)sec[1])) return 0;
    n += (sec[0] - '0') * 10 + sec[1] - '0';
  }
  if (min) {
    if (min == s + 4 && min[-1] != ':') return 0;
    if (!isdigit((unsigned char)min[0]) || !isdigit((unsigned char)min[1]) || min[0] > '5') return 0;
    n += ((min[0] - '0') * 10 + min[1] - '0') * 60;
  }
  if (s[0] != '+' && s[0] != '-') return 0;
  if (!isdigit((unsigned char)s[1]) || !isdigit((unsigned char)s[2])) return 0;
  n += ((s[1] - '0') * 10 + s[2] - '0') * 3600;
  if (s[0] == '-') {
    if (n == 0) return 1;
    n = -n;
  }
  *off = n;
  return 2;
}
static void time_offset_range(long off) {
  if (off <= -86400 || off >= 86400) mrbbc_raise("ArgumentError", "utc_offset out of range");
}
/* a zone argument (in:, the zone of Time.new, getlocal's): 1 UTC, 2 a fixed offset; the errors are CRuby's */
static int time_zone_arg(const MV *z, long *off) {
  char msg[256];
  if (tag_of(z) == MRBBC_STR) {
    int r = utc_offset_str(str_of(z)->p, str_of(z)->len, off);
    if (r == 0) {
      snprintf(msg, sizeof msg, "\"+HH:MM\", \"-HH:MM\", \"UTC\" or \"A\"..\"I\",\"K\"..\"Z\" expected for utc_offset: %.*s",
               (int)(str_of(z)->len < 120 ? str_of(z)->len : 120), str_of(z)->p);
      mrbbc_raise("ArgumentError", msg);
    }
    if (r == 2) time_offset_range(*off);
    return r;
  }
  if (tag_of(z) == MRBBC_INT) {
    if (int_of(z) <= -86400 || int_of(z) >= 86400) mrbbc_raise("ArgumentError", "utc_offset out of range");
    *off = (long)int_of(z);
    return 2;
  }
  if (tag_of(z) == MRBBC_FLT && flt_of(z) == floor(flt_of(z))) {
    double d = flt_of(z);
    if (d <= -86400 || d >= 86400) mrbbc_raise("ArgumentError", "utc_offset out of range");
    *off = (long)d;
    return 2;
  }
  if (tag_of(z) == MRBBC_FLT) mrbbc_raise("NotImplementedError", "a Rational UTC offset is not lowered yet");
  if (tag_of(z) == MRBBC_SYM) mrbbc_raise("NotImplementedError", "a :dst or :std zone is not lowered yet");
  (void)tv_of_num(z);
  mrbbc_raise("NotImplementedError", "a timezone object is not lowered yet");
}
/* the zone of t becomes the argument's (time_zonelocal); nil leaves it */
static void time_set_zone(MTime *t, const MV *z) {
  long off = 0;
  if (tag_of(z) == MRBBC_NIL) return;
  if (time_zone_arg(z, &off) == 1) {
    t->mode = TM_UTC;
    t->off = 0;
  } else {
    t->mode = TM_FIXED;
    t->off = (int32_t)off;
  }
}

/* the keywords of Time.now, Time.at and Time.new: in: (and precision:, ignored, for new) */
static MV time_kw_in(const MV *argv, long argc, long kw, int allow_precision) {
  MV in = nil_value();
  long i;
  const MHash *h;
  char msg[200];
  if (kw != 1) return in;
  h = hash_of(&argv[argc + 1]);
  for (i = 0; i < h->len; i++) {
    const MV *key = &h->keys[i];
    if (tag_of(key) == MRBBC_SYM && strcmp(sym_of(key), "in") == 0) in = h->vals[i];
    else if (!(allow_precision && tag_of(key) == MRBBC_SYM && strcmp(sym_of(key), "precision") == 0)) {
      Buf b = BUF_INIT;
      inspect_value(&b, key);
      snprintf(msg, sizeof msg, "unknown keyword: %.*s", (int)(b.n < 120 ? b.n : 120), b.p ? b.p : "");
      buf_release(&b);
      mrbbc_raise("ArgumentError", msg);
    }
  }
  return in;
}

/* ---- Time.utc, Time.local and Time.new: the calendar arguments (time_arg) ---- */
static int64_t time_obj2int64(const MV *v) {
  char msg[200];
  if (tag_of(v) == MRBBC_STR) {
    const MStr *s = str_of(v);
    long i = 0, start;
    int neg = 0;
    int64_t r = 0;
    while (i < s->len && isspace((unsigned char)s->p[i])) i++;
    if (i < s->len && (s->p[i] == '+' || s->p[i] == '-')) neg = s->p[i++] == '-';
    start = i;
    for (; i < s->len && (isdigit((unsigned char)s->p[i]) || (s->p[i] == '_' && i > start && i + 1 < s->len &&
                                                               isdigit((unsigned char)s->p[i + 1]))); i++) {
      if (s->p[i] == '_') continue;
      if (__builtin_mul_overflow(r, (int64_t)10, &r) || __builtin_add_overflow(r, (int64_t)(s->p[i] - '0'), &r))
        mrbbc_raise("NotImplementedError", "a Time past 64-bit fields is not lowered yet");
    }
    while (i < s->len && isspace((unsigned char)s->p[i])) i++;
    if (i == start || i != s->len) {
      Buf b = BUF_INIT;
      inspect_value(&b, v);
      snprintf(msg, sizeof msg, "invalid value for Integer(): %.*s", (int)(b.n < 120 ? b.n : 120), b.p ? b.p : "");
      buf_release(&b);
      mrbbc_raise("ArgumentError", msg);
    }
    return neg ? -r : r;
  }
  if (tag_of(v) == MRBBC_INT) return int_of(v);
  if (tag_of(v) == MRBBC_FLT) return int_arg(v);
  if (tag_of(v) == MRBBC_NIL) mrbbc_raise("TypeError", "no implicit conversion from nil to integer");
  if (tag_of(v) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "a Time past 64-bit fields is not lowered yet");
  snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", class_name(v));
  mrbbc_raise("TypeError", msg);
}
/* obj2ubits: a field that must fit in bits (NUM2INT, so past 32 bits is CRuby's RangeError) */
static int time_ubits(const MV *v, unsigned bits) {
  int64_t r = time_obj2int64(v);
  char msg[120];
  if (r < INT_MIN || r > INT_MAX) {
    snprintf(msg, sizeof msg, "integer %lld too %s to convert to 'int'", (long long)r, r < 0 ? "small" : "big");
    mrbbc_raise("RangeError", msg);
  }
  if (r < 0 || r > (int64_t)((1u << bits) - 1)) mrbbc_raise("ArgumentError", "argument out of range");
  return (int)r;
}
static int time_month_arg(const MV *v) {
  static const char months[][4] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
  int i;
  if (tag_of(v) == MRBBC_STR && str_of(v)->len == 3) {
    for (i = 0; i < 12; i++)
      if (t_casecmp3(str_of(v)->p, months[i])) return i + 1;
  }
  return time_ubits(v, 4);
}
/* the seconds argument: whole seconds and the subsecond instant (obj2subsecx) */
static int time_sec_arg(const MV *v, TV *sub) {
  TV t;
  *sub = tv_ns(0, 0);
  if (tag_of(v) == MRBBC_STR) return time_ubits(v, 6);
  t = tv_of_num(v);
  *sub = t;
  sub->sec = 0;
  if (t.sec < 0 || t.sec > 63) mrbbc_raise("ArgumentError", "argument out of range");
  return (int)t.sec;
}
/* the usec argument (Time.utc's seventh): its instant in seconds */
static TV time_usec_arg(const MV *v) {
  TV ratio;
  if (tv_of_ratio(v, 1000, &ratio)) return ratio;
  if (tag_of(v) == MRBBC_STR) return tv_ns(0, time_obj2int64(v) * 1000);
  if (tag_of(v) == MRBBC_INT) {
    int64_t ns;
    if (__builtin_mul_overflow(int_of(v), (int64_t)1000, &ns)) tv_range_fail();
    return tv_ns(0, ns);
  }
  if (tag_of(v) == MRBBC_FLT) {
    double ns = flt_of(v) * 1000.0;
    if (ns == floor(ns) && ns / 1000.0 == flt_of(v) && fabs(ns) < 9e18) return tv_ns(0, (int64_t)ns);
    return tv_of_double(flt_of(v) / 1e6);
  }
  return tv_of_num(v);
}

typedef struct TArgs { int64_t year; int mon, mday, hour, min, sec; TV sub; } TArgs;

static void time_normalize_mday(TArgs *a) {
  switch (a->mon) {
    case 2: {
      int m2 = t_leap(a->year) ? 29 : 28;
      if (a->mday > m2) { a->mday -= m2; a->mon++; }
      break;
    }
    case 4: case 6: case 9: case 11:
      if (a->mday == 31) { a->mon++; a->mday = 1; }
      break;
  }
}
static void time_validate(const TArgs *a) {
  if (a->mon < 1 || a->mon > 12) mrbbc_raise("ArgumentError", "mon out of range");
  if (a->mday < 1 || a->mday > 31) mrbbc_raise("ArgumentError", "mday out of range");
  if (a->hour < 0 || a->hour > 24) mrbbc_raise("ArgumentError", "hour out of range");
  if (a->min < 0 || a->min > (a->hour == 24 ? 0 : 59)) mrbbc_raise("ArgumentError", "min out of range");
  if (a->sec < 0 || a->sec > (a->hour == 24 ? 0 : 60)) mrbbc_raise("ArgumentError", "sec out of range");
  if (a->hour == 24 && tv_cmp(&a->sub, &(TV){0, 0, TF_NS, 0}) != 0) mrbbc_raise("ArgumentError", "subsecx out of range");
}
/* the fields read as UTC (timegmw), plus the subseconds */
static TV time_args_utc(const TArgs *a) {
  int64_t days, s;
  if (a->year < -100000000000LL || a->year > 100000000000LL) tv_range_fail();
  days = days_from_civil(a->year, a->mon, a->mday);
  s = days * 86400 + a->hour * 3600 + a->min * 60 + a->sec;
  return tv_add(tv_ns(s, 0), a->sub);
}
/* the fields read in the process's zone (mktime; a time in a DST gap or overlap is the C library's choice) */
static TV time_args_local(const TArgs *a) {
  struct tm tm;
  time_t tt;
  TArgs b = *a;
  int64_t extra = 0;
  if (b.hour == 24) { b.hour = 23; extra = 3600; }
  if (b.year - 1900 < INT_MIN || b.year - 1900 > INT_MAX) tv_range_fail();
  memset(&tm, 0, sizeof tm);
  tm.tm_year = (int)(b.year - 1900);
  tm.tm_mon = b.mon - 1;
  tm.tm_mday = b.mday;
  tm.tm_hour = b.hour;
  tm.tm_min = b.min;
  tm.tm_sec = b.sec;
  tm.tm_isdst = -1;
  tt = mktime(&tm);
  if (tt == (time_t)-1 && !(tm.tm_year == 69 && tm.tm_mon == 11 && tm.tm_mday == 31 && tm.tm_hour == 23 && tm.tm_min == 59))
    mrbbc_raise("ArgumentError", "time out of range");
  return tv_add(tv_ns((int64_t)tt + extra, 0), a->sub);
}

/* time_arg: Time.utc/gm/local/mktime's 1..8 arguments (the seventh is usec, the eighth ignored) or 10 (Time#to_a's) */
static void time_read_args(TArgs *a, const MV *v, long argc) {
  const MV *year, *mon = NULL, *mday = NULL, *hour = NULL, *min = NULL, *sec = NULL, *usec = NULL;
  char msg[120];
  if (argc == 10) {
    year = &v[5]; mon = &v[4]; mday = &v[3]; hour = &v[2]; min = &v[1]; sec = &v[0];
  } else if (argc >= 1 && argc <= 8) {
    year = &v[0];
    if (argc > 1) mon = &v[1];
    if (argc > 2) mday = &v[2];
    if (argc > 3) hour = &v[3];
    if (argc > 4) min = &v[4];
    if (argc > 5) sec = &v[5];
    if (argc == 7 && tag_of(&v[6]) != MRBBC_NIL) usec = &v[6];
  } else {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..8)", argc);
    mrbbc_raise("ArgumentError", msg);
  }
  a->year = time_obj2int64(year);
  a->mon = mon == NULL || tag_of(mon) == MRBBC_NIL ? 1 : time_month_arg(mon);
  a->mday = mday == NULL || tag_of(mday) == MRBBC_NIL ? 1 : time_ubits(mday, 5);
  time_normalize_mday(a);
  a->hour = hour == NULL || tag_of(hour) == MRBBC_NIL ? 0 : time_ubits(hour, 5);
  a->min = min == NULL || tag_of(min) == MRBBC_NIL ? 0 : time_ubits(min, 6);
  a->sub = tv_ns(0, 0);
  if (usec != NULL) {
    a->sec = sec == NULL || tag_of(sec) == MRBBC_NIL ? 0 : time_ubits(sec, 6);
    a->sub = time_usec_arg(usec);
  } else {
    a->sec = sec == NULL || tag_of(sec) == MRBBC_NIL ? 0 : time_sec_arg(sec, &a->sub);
  }
  time_validate(a);
}

/* ---- the class methods ---- */
static TV time_now_tv(void) {
#if MRBBC_HAS_CLOCK_GETTIME
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) return tv_ns((int64_t)ts.tv_sec, ts.tv_nsec);
#endif
  return tv_ns((int64_t)time(NULL), 0);
}

static void time_s_at(MV *dst, const MV *argv, long argc, long kw) {
  MV in = time_kw_in(argv, argc, kw, 0);
  TV v;
  int mode = TM_LOCAL;
  int32_t off = 0;
  char msg[200];
  if (argc < 1 || argc > 3) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..3)", argc);
    mrbbc_raise("ArgumentError", msg);
  }
  if (argc == 1 && tag_of(&argv[1]) == MRBBC_TIME) {
    const MTime *s = time_of(&argv[1]);
    v = s->v;
    mode = s->mode;
    off = s->off;
  } else if (argc == 1) {
    v = tv_of_num(&argv[1]);
  } else {
    int64_t scale = 1000;  /* nanoseconds per unit: :microsecond, the default */
    const MV *sub = &argv[2];
    TV s;
    if (argc == 3) {
      const MV *u = &argv[3];
      const char *un = tag_of(u) == MRBBC_SYM ? sym_of(u) : "";
      if (strcmp(un, "nanosecond") == 0 || strcmp(un, "nsec") == 0) scale = 1;
      else if (strcmp(un, "microsecond") == 0 || strcmp(un, "usec") == 0) scale = 1000;
      else if (strcmp(un, "millisecond") == 0) scale = 1000000;
      else {
        MV s2 = to_s_string(u);
        snprintf(msg, sizeof msg, "unexpected unit: %.*s", (int)(str_of(&s2)->len < 120 ? str_of(&s2)->len : 120), str_of(&s2)->p);
        mrbbc_raise("ArgumentError", msg);
      }
    }
    v = tv_of_num(&argv[1]);
    if (tag_of(sub) == MRBBC_INT) {
      int64_t ns;
      if (__builtin_mul_overflow(int_of(sub), scale, &ns)) tv_range_fail();
      s = tv_ns(0, ns);
    } else if (tag_of(sub) == MRBBC_FLT) {
      double ns = flt_of(sub) * (double)scale;
      if (ns == floor(ns) && ns / (double)scale == flt_of(sub) && fabs(ns) < 9e18) s = tv_ns(0, (int64_t)ns);
      else s = tv_of_double(flt_of(sub) * ((double)scale / 1e9));
    } else if (!tv_of_ratio(sub, scale, &s)) {
      s = tv_of_num(sub);
    }
    v = tv_add(v, s);
  }
  {
    MTime tmp;
    tmp.v = v;
    tmp.mode = mode;
    tmp.off = off;
    time_set_zone(&tmp, &in);
    mv_fstore(dst, time_value(tmp.v, tmp.mode, tmp.off));
  }
}

static void time_s_utc_local(MV *dst, const MV *argv, long argc, int utc) {
  TArgs a;
  time_read_args(&a, &argv[1], argc);
  if (utc) mv_fstore(dst, time_value(time_args_utc(&a), TM_UTC, 0));
  else mv_fstore(dst, time_value(time_args_local(&a), TM_LOCAL, 0));
}

/* Time.new: now, or the calendar fields with a zone (time_init_args, time_init_vtm); a String argument is not lowered */
RT_SHARED void time_init(const MV *obj, long argc, long kw) {
  const MV *v = &obj[1];
  MV in = time_kw_in(obj, argc, kw, 1);
  MTime *t = time_of(obj);
  const MV *zone = argc == 7 ? &v[6] : NULL;
  char msg[120];
  if (argc > 7) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..7)", argc);
    mrbbc_raise("ArgumentError", msg);
  }
  if (zone != NULL && tag_of(zone) != MRBBC_NIL && tag_of(&in) != MRBBC_NIL)
    mrbbc_raise("ArgumentError", "timezone argument given as positional and keyword arguments");
  if (zone == NULL || tag_of(zone) == MRBBC_NIL) zone = &in;
  if (argc == 0) {
    t->v = time_now_tv();
    t->mode = TM_LOCAL;
    t->off = 0;
    time_set_zone(t, zone);
    return;
  }
  if (argc == 1 && tag_of(&v[0]) == MRBBC_STR)
    mrbbc_raise("NotImplementedError", "Time.new of a String is not lowered yet");
  {
    TArgs a;
    long off = 0;
    int zk = 0;
    a.year = time_obj2int64(&v[0]);
    a.mon = argc < 2 || tag_of(&v[1]) == MRBBC_NIL ? 1 : time_month_arg(&v[1]);
    a.mday = argc < 3 || tag_of(&v[2]) == MRBBC_NIL ? 1 : time_ubits(&v[2], 5);
    a.hour = argc < 4 || tag_of(&v[3]) == MRBBC_NIL ? 0 : time_ubits(&v[3], 5);
    a.min = argc < 5 || tag_of(&v[4]) == MRBBC_NIL ? 0 : time_ubits(&v[4], 6);
    a.sub = tv_ns(0, 0);
    a.sec = argc < 6 || tag_of(&v[5]) == MRBBC_NIL ? 0 : time_sec_arg(&v[5], &a.sub);
    if (tag_of(zone) != MRBBC_NIL) zk = time_zone_arg(zone, &off);
    time_validate(&a);
    time_normalize_mday(&a);
    if (zk == 1) {
      t->v = time_args_utc(&a);
      t->mode = TM_UTC;
      t->off = 0;
    } else if (zk == 2) {
      t->v = tv_add(time_args_utc(&a), tv_ns(-off, 0));
      t->mode = TM_FIXED;
      t->off = (int32_t)off;
    } else {
      t->v = time_args_local(&a);
      t->mode = TM_LOCAL;
      t->off = 0;
    }
  }
}

/* ---- strftime (CRuby's strftime.c) ---- */
enum { TS_LEFT = 1, TS_CHCASE = 2, TS_LOWER = 4, TS_UPPER = 8 };

static void ts_case(char *s, long n, int flags) {
  long i;
  if ((flags & (TS_UPPER | TS_LOWER)) == TS_UPPER) {
    for (i = 0; i < n; i++) s[i] = (char)toupper((unsigned char)s[i]);
  } else if ((flags & (TS_UPPER | TS_LOWER)) == TS_LOWER) {
    for (i = 0; i < n; i++) s[i] = (char)tolower((unsigned char)s[i]);
  }
}
static void ts_fill(Buf *b, int flags, int precision, char padding, long i) {
  if (!(flags & TS_LEFT) && precision > i) {
    long k;
    for (k = 0; k < precision - i; k++) buf_char(b, padding ? padding : ' ');
  }
}
/* FMT: a number with a default padding and width */
static void ts_num(Buf *b, int flags, int precision, char padding, char def_pad, int def_prec, long long val) {
  char t[96];
  int prec = (flags & TS_LEFT) ? 1 : precision <= 0 ? def_prec : precision;
  if (prec > 1024) prec = 1024;
  if (padding == '0' || (!padding && def_pad == '0')) snprintf(t, sizeof t, "%0*lld", prec > 80 ? 80 : prec, val);
  else snprintf(t, sizeof t, "%*lld", prec > 80 ? 80 : prec, val);
  if (prec > 80) {
    long n = (long)strlen(t), k;
    for (k = n; k < prec; k++) buf_char(b, (padding == '0' || (!padding && def_pad == '0')) ? '0' : ' ');
  }
  buf_str(b, t);
}
static int ts_weeknumber(const TFields *f, int firstweekday) {
  int wday = f->wday, ret;
  if (firstweekday == 1) wday = wday == 0 ? 6 : wday - 1;
  ret = (f->yday - 1 + 7 - wday) / 7;
  return ret < 0 ? 0 : ret;
}
/* iso8601wknum of the fields (yday 0-based in y0, the year mod 400 for its leap years) */
static int ts_iso_week(int64_t year, int mon, int mday, int wday, int yday0) {
  int weeknum, jan1day, w = wday == 0 ? 6 : wday - 1;
  weeknum = (yday0 + 7 - w) / 7;
  if (weeknum < 0) weeknum = 0;
  jan1day = wday - (yday0 % 7);
  if (jan1day < 0) jan1day += 7;
  switch (jan1day) {
    case 1: break;
    case 2: case 3: case 4: weeknum++; break;
    default:
      if (weeknum == 0) {
        int64_t y = year - 1;
        weeknum = ts_iso_week(y, 12, 31, jan1day == 0 ? 6 : jan1day - 1, 364 + t_leap(y));
      }
      break;
  }
  if (mon == 12) {
    if ((wday == 1 && mday >= 29 && mday <= 31) || (wday == 2 && (mday == 30 || mday == 31)) || (wday == 3 && mday == 31))
      weeknum = 1;
  }
  return weeknum;
}
/* the digits of the subseconds, p of them, floored (%L, %N, xmlschema) */
static void ts_subsec(Buf *b, const TV *v, int p) {
  char t[16];
  int k;
  if (p <= 9) {
    snprintf(t, sizeof t, "%09ld", (long)v->nsec);
    buf_put(b, t, (size_t)p);
    return;
  }
  snprintf(t, sizeof t, "%09ld", (long)v->nsec);
  buf_str(b, t);
  if (v->kind == TF_NS) {
    for (k = 9; k < p; k++) buf_char(b, '0');
    return;
  }
  {
    uint64_t m;
    int kk;
    if (v->kind != TF_DY) mrbbc_raise("NotImplementedError", "the digits of an inexact Time fraction are not lowered yet");
    dy_parts(v->fd, &m, &kk);
    if (kk > 59) mrbbc_raise("NotImplementedError", "the digits of this Time fraction are not lowered yet");
    {
      uint64_t mask = ((uint64_t)1 << kk) - 1, r = m;
      for (k = 0; k < p; k++) {
        r *= 10;
        if (k >= 9) buf_char(b, (char)('0' + (r >> kk)));
        r &= mask;
      }
    }
  }
}

static int time_strftime(Buf *b, const char *fmt, long len, const MTime *t, const TFields *f);

static void ts_composite(Buf *b, const char *sub, const MTime *t, const TFields *f, int flags, int precision, char padding) {
  Buf o = BUF_INIT;
  time_strftime(&o, sub, (long)strlen(sub), t, f);
  if (o.n > 0) ts_case(o.p, (long)o.n, flags);
  if (precision > (long)o.n) {
    long k;
    for (k = 0; k < precision - (long)o.n; k++) buf_char(b, padding ? padding : ' ');
  }
  if (o.n > 0) buf_put(b, o.p, o.n);
  buf_release(&o);
}

/* 0 when the format ends inside a directive (CRuby's "invalid format") */
static int time_strftime(Buf *b, const char *format, long flen, const MTime *t, const TFields *f) {
  static const char *const days_l[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  static const char *const months_l[] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                         "September", "October", "November", "December"};
  const char *end = format + flen;
  int gmt = t->mode == TM_UTC;
  while (format < end) {
    const char *sp, *tp = NULL;
    long i = 0;
    int precision = -1, flags = 0, colons = 0;
    char padding = 0;
    const char *pct = memchr(format, '%', (size_t)(end - format));
    if (pct == NULL) pct = end;
    buf_put(b, format, (size_t)(pct - format));
    format = pct;
    if (format == end) break;
    sp = format;
  again:
    if (++format >= end) goto unknown;
    switch (*format) {
      case '%':
        ts_fill(b, flags, precision, padding, 1);
        buf_char(b, '%');
        format++;
        continue;
      case 'a': case 'A':
        if (flags & TS_CHCASE) { flags &= ~(TS_LOWER | TS_CHCASE); flags |= TS_UPPER; }
        tp = days_l[f->wday];
        i = *format == 'a' ? 3 : (long)strlen(tp);
        break;
      case 'h': case 'b': case 'B':
        if (flags & TS_CHCASE) { flags &= ~(TS_LOWER | TS_CHCASE); flags |= TS_UPPER; }
        tp = months_l[f->mon - 1];
        i = *format == 'B' ? (long)strlen(tp) : 3;
        break;
      case 'c': ts_composite(b, "%a %b %e %H:%M:%S %Y", t, f, flags, precision, padding); format++; continue;
      case 'd': ts_num(b, flags, precision, padding, '0', 2, f->mday); format++; continue;
      case 'H': ts_num(b, flags, precision, padding, '0', 2, f->hour); format++; continue;
      case 'I': case 'l': {
        int h = f->hour == 0 ? 12 : f->hour > 12 ? f->hour - 12 : f->hour;
        ts_num(b, flags, precision, padding, *format == 'I' ? '0' : ' ', 2, h);
        format++;
        continue;
      }
      case 'j': ts_num(b, flags, precision, padding, '0', 3, f->yday); format++; continue;
      case 'm': ts_num(b, flags, precision, padding, '0', 2, f->mon); format++; continue;
      case 'M': ts_num(b, flags, precision, padding, '0', 2, f->min); format++; continue;
      case 'p': case 'P':
        if ((*format == 'p' && (flags & TS_CHCASE)) || (*format == 'P' && !(flags & (TS_CHCASE | TS_UPPER)))) {
          flags &= ~(TS_UPPER | TS_CHCASE);
          flags |= TS_LOWER;
        }
        tp = f->hour < 12 ? "AM" : "PM";
        i = 2;
        break;
      case 's': ts_num(b, flags, precision, padding, '0', 1, t->v.sec); format++; continue;
      case 'S': ts_num(b, flags, precision, padding, '0', 2, f->sec); format++; continue;
      case 'U': ts_num(b, flags, precision, padding, '0', 2, ts_weeknumber(f, 0)); format++; continue;
      case 'W': ts_num(b, flags, precision, padding, '0', 2, ts_weeknumber(f, 1)); format++; continue;
      case 'w': ts_num(b, flags, precision, padding, '0', 1, f->wday); format++; continue;
      case 'u': ts_num(b, flags, precision, padding, '0', 1, f->wday == 0 ? 7 : f->wday); format++; continue;
      case 'x': case 'D': ts_composite(b, "%m/%d/%y", t, f, flags, precision, padding); format++; continue;
      case 'X': case 'T': ts_composite(b, "%H:%M:%S", t, f, flags, precision, padding); format++; continue;
      case 'F': ts_composite(b, "%Y-%m-%d", t, f, flags, precision, padding); format++; continue;
      case 'r': ts_composite(b, "%I:%M:%S %p", t, f, flags, precision, padding); format++; continue;
      case 'R': ts_composite(b, "%H:%M", t, f, flags, precision, padding); format++; continue;
      case 'v': ts_composite(b, "%e-%^b-%4Y", t, f, flags, precision, padding); format++; continue;
      case 'y': ts_num(b, flags, precision, padding, '0', 2, t_fmod(f->year, 100)); format++; continue;
      case 'Y': ts_num(b, flags, precision, padding, '0', f->year >= 0 ? 4 : 5, f->year); format++; continue;
      case 'C': ts_num(b, flags, precision, padding, '0', 2, t_fdiv(f->year, 100)); format++; continue;
      case 'e': ts_num(b, flags, precision, padding, ' ', 2, f->mday); format++; continue;
      case 'k': ts_num(b, flags, precision, padding, ' ', 2, f->hour); format++; continue;
      case 'n': ts_fill(b, flags, precision, padding, 1); buf_char(b, '\n'); format++; continue;
      case 't': ts_fill(b, flags, precision, padding, 1); buf_char(b, '\t'); format++; continue;
      case 'V': case 'G': case 'g': {
        int64_t y4 = t_fmod(f->year, 400) + 100 + 1900;
        int w = ts_iso_week(y4, f->mon, f->mday, f->wday, f->yday - 1);
        if (*format == 'V') {
          ts_num(b, flags, precision, padding, '0', 2, w);
        } else {
          int64_t yv = f->year;
          if (f->mon == 12 && w == 1) yv++;
          else if (f->mon == 1 && w >= 52) yv--;
          if (*format == 'G') ts_num(b, flags, precision, padding, '0', yv >= 0 ? 4 : 5, yv);
          else ts_num(b, flags, precision, padding, '0', 2, t_fmod(yv, 100));
        }
        format++;
        continue;
      }
      case 'L': case 'N':
        if (precision <= 0) precision = *format == 'L' ? 3 : 9;
        if (precision > 4096) mrbbc_raise("NotImplementedError", "a strftime width this large is not lowered yet");
        ts_subsec(b, &t->v, precision);
        format++;
        continue;
      case 'z': {
        long off = gmt ? 0 : f->off;
        int sign = 1, zs;
        char zb[160];
        int n;
        if (off < 0 || (gmt && (flags & TS_LEFT))) { off = -off; sign = -1; }
        switch (colons) {
          case 0: zs = 5; break;
          case 1: zs = 6; break;
          case 2: zs = 9; break;
          case 3: zs = off % 3600 == 0 ? 3 : off % 60 == 0 ? 6 : 9; break;
          default: format--; goto unknown;
        }
        if (precision < zs) precision = zs;
        if (precision > 100) precision = 100;
        precision -= zs - 2;
        n = snprintf(zb, sizeof zb, padding == ' ' ? "%+*ld" : "%+.*ld", precision + (padding == ' '), sign * (off / 3600));
        if (sign < 0 && off < 3600) *(padding == ' ' ? zb + n - 2 : zb) = '-';
        buf_put(b, zb, (size_t)n);
        off %= 3600;
        format++;
        if (colons == 3 && off == 0) continue;
        if (colons >= 1) buf_char(b, ':');
        snprintf(zb, sizeof zb, "%02d", (int)(off / 60));
        buf_str(b, zb);
        off %= 60;
        if (colons == 3 && off == 0) continue;
        if (colons >= 2) {
          snprintf(zb, sizeof zb, ":%02d", (int)off);
          buf_str(b, zb);
        }
        continue;
      }
      case 'Z':
        if (flags & TS_CHCASE) { flags &= ~(TS_UPPER | TS_CHCASE); flags |= TS_LOWER; }
        if (gmt) { tp = "UTC"; i = 3; }
        else if (f->zone_kind == 0) i = 0;
        else { tp = f->zone; i = (long)strlen(tp); }
        break;
      case 'E':
        if (format + 1 >= end || !strchr("cCxXyY", format[1])) goto unknown;
        goto again;
      case 'O':
        if (format + 1 >= end || !strchr("deHkIlmMSuUVwWy", format[1])) goto unknown;
        goto again;
      case '-':
        if (precision > 0) goto unknown;
        flags |= TS_LEFT;
        padding = 0;
        precision = 0;
        goto again;
      case '^':
        if (precision > 0) goto unknown;
        flags |= TS_UPPER;
        goto again;
      case '#':
        if (precision > 0) goto unknown;
        flags |= TS_CHCASE;
        goto again;
      case '_':
        if (precision > 0) goto unknown;
        padding = ' ';
        goto again;
      case ':':
        for (colons = 1; colons <= 3; ++colons) {
          if (format + colons >= end) goto unknown;
          if (format[colons] == 'z') break;
          if (format[colons] != ':') goto unknown;
        }
        format += colons - 1;
        goto again;
      case '0':
        padding = '0';
        /* fallthrough */
      case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9': {
        unsigned long u = 0;
        int ov = 0;
        while (format < end && isdigit((unsigned char)*format)) {
          u = u * 10 + (unsigned long)(*format - '0');
          if (u > INT_MAX) ov = 1;
          format++;
        }
        format--;
        if (ov) goto unknown;
        precision = (int)u;
        goto again;
      }
      default:
      unknown:
        if (format >= end) return 0;
        i = format - sp + 1;
        tp = sp;
        precision = -1;
        flags = 0;
        padding = 0;
        break;
    }
    if (i) {
      long start;
      if (precision > 1 << 20) mrbbc_raise("NotImplementedError", "a strftime width this large is not lowered yet");
      ts_fill(b, flags, precision, padding, i);
      start = (long)b->n;
      buf_put(b, tp, (size_t)i);
      ts_case(b->p + start, i, flags);
    }
    format++;
  }
  return 1;
}

static MV time_format(const MTime *t, const char *fmt, unsigned char enc) {
  TFields f;
  Buf b = BUF_INIT;
  MV r;
  time_fields(t, &f);
  time_strftime(&b, fmt, (long)strlen(fmt), t, &f);
  r = new_str_enc(enc, b.p ? b.p : "", (long)b.n);
  buf_release(&b);
  return r;
}

/* Time#inspect (CRuby 4.0: the subseconds, their digits without trailing zeros, or a fraction for a Float's) */
RT_SHARED void time_inspect_buf(Buf *b, const MTime *t) {
  TFields f;
  char h[64];
  time_fields(t, &f);
  time_strftime(b, "%Y-%m-%d %H:%M:%S", 17, t, &f);
  if (t->v.kind == TF_NS) {
    if (t->v.nsec != 0) {
      int n;
      snprintf(h, sizeof h, ".%09ld", (long)t->v.nsec);
      for (n = (int)strlen(h); h[n - 1] == '0'; n--) {}
      buf_put(b, h, (size_t)n);
    }
  } else {
    uint64_t m;
    int k;
    if (t->v.kind != TF_DY) mrbbc_raise("NotImplementedError", "inspect of an inexact Time fraction is not lowered yet");
    dy_parts(t->v.fd, &m, &k);
    if (k > 63) mrbbc_raise("NotImplementedError", "inspect of this Time fraction is not lowered yet");
    snprintf(h, sizeof h, " %llu/%llu", (unsigned long long)m, (unsigned long long)((uint64_t)1 << k));
    buf_str(b, h);
  }
  if (t->mode == TM_UTC) {
    buf_str(b, " UTC");
  } else {
    long off = f.off;
    char sign = off < 0 ? (off = -off, '-') : '+';
    snprintf(h, sizeof h, " %c%02ld%02ld", sign, off / 3600, off / 60 % 60);
    buf_str(b, h);
    if (off % 60) {
      snprintf(h, sizeof h, "%02ld", off % 60);
      buf_str(b, h);
    }
  }
}

/* Time#xmlschema / iso8601(digits) */
static MV time_xmlschema(const MTime *t, const MV *digits) {
  TFields f;
  Buf b = BUF_INIT;
  char h[64];
  int64_t nd = 0;
  MV r;
  if (digits != NULL) {
    nd = int_arg(digits);
    if (nd < 0) nd = 0;
    if (nd > 4096) mrbbc_raise("NotImplementedError", "xmlschema of this many digits is not lowered yet");
  }
  time_fields(t, &f);
  if (f.year >= -9999 && f.year <= 9999) snprintf(h, sizeof h, "%0*lld", f.year < 0 ? 5 : 4, (long long)f.year);
  else snprintf(h, sizeof h, "%lld", (long long)f.year);
  buf_str(&b, h);
  snprintf(h, sizeof h, "-%02d-%02dT%02d:%02d:%02d", f.mon, f.mday, f.hour, f.min, f.sec);
  buf_str(&b, h);
  if (nd > 0) {
    buf_char(&b, '.');
    ts_subsec(&b, &t->v, (int)nd);
  }
  if (t->mode == TM_UTC) {
    buf_char(&b, 'Z');
  } else {
    long off = f.off;
    char sign = off < 0 ? '-' : '+';
    if (off < 0) off = -off;
    off /= 60;
    snprintf(h, sizeof h, "%c%02ld:%02ld", sign, off / 60, off % 60);
    buf_str(&b, h);
  }
  r = new_str_enc(MRBBC_ENC_USASCII, b.p, (long)b.n);
  buf_release(&b);
  return r;
}

/* round, floor and ceil (digits 0..): mode 0 round (a half goes up), 1 floor, 2 ceil */
static MV time_round_impl(const MTime *t, const MV *digits, int mode) {
  int64_t nd = 0, unit = 1, r;
  int k, extra;
  TV v = t->v;
  if (digits != NULL && tag_of(digits) != MRBBC_NIL) {
    nd = int_arg(digits);
    if (nd < 0) mrbbc_raise("ArgumentError", "negative ndigits given");
  }
  if (nd >= 9) {
    if (v.kind == TF_NS) return time_value(v, t->mode, t->off);
    mrbbc_raise("NotImplementedError", "rounding an inexact Time fraction past nanoseconds is not lowered yet");
  }
  for (k = 0; k < 9 - nd; k++) unit *= 10;
  r = v.nsec % unit;
  extra = v.kind != TF_NS; /* a fraction past the nanoseconds */
  if (mode == 1 || (mode == 0 && (r * 2 + (extra ? 1 : 0) < unit))) {
    v = tv_ns(v.sec, v.nsec - r);
  } else if (mode == 2 && r == 0 && !extra) {
    v = tv_ns(v.sec, v.nsec);
  } else if (mode == 0 && extra && r * 2 + 1 == unit) {
    /* r + e against unit / 2 with e in (0, 1): e < 1/2 rounds down */
    int down;
    if (v.kind == TF_DY) {
      uint64_t m;
      int kk;
      dy_parts(v.fd, &m, &kk);
      down = kk > 10 && dy_nsec(m, kk - 1) == 2 * (int64_t)v.nsec;
    } else {
      down = v.fd * 1e9 - floor(v.fd * 1e9) < 0.5;
    }
    v = down ? tv_ns(v.sec, v.nsec - r) : tv_ns(v.sec, v.nsec - r + unit);
  } else {
    v = tv_ns(v.sec, v.nsec - r + unit);
  }
  return time_value(v, t->mode, t->off);
}

static void time_check_mutable(const MV *v) {
  if (HDR(ptr_of(v))->frozen) {
    Buf b = BUF_INIT;
    char msg[200];
    time_inspect_buf(&b, time_of(v));
    snprintf(msg, sizeof msg, "can't modify frozen Time: %.*s", (int)(b.n < 120 ? b.n : 120), b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("FrozenError", msg);
  }
}

RT_SHARED int time_eq_values(const MV *a, const MV *b) {
  return tag_of(a) == MRBBC_TIME && tag_of(b) == MRBBC_TIME && tv_cmp(&time_of(a)->v, &time_of(b)->v) == 0;
}

/* + - < <= > >= == != <=> with a Time on the left */
RT_SHARED void time_binop(int op, MV *dst, const MV *a, const MV *b) {
  const MTime *t = time_of(a);
  switch (op) {
    case MRBBC_OP_ADD:
    case MRBBC_OP_SUB:
      if (tag_of(b) == MRBBC_TIME) {
        if (op == MRBBC_OP_ADD) mrbbc_raise("TypeError", "time + time?");
        {
          const TV *x = &t->v, *y = &time_of(b)->v;
          int64_t ds, ns;
          if (x->kind == TF_NS && y->kind == TF_NS && !__builtin_sub_overflow(x->sec, y->sec, &ds) &&
              !__builtin_mul_overflow(ds, (int64_t)1000000000, &ns) && !__builtin_add_overflow(ns, (int64_t)(x->nsec - y->nsec), &ns)) {
            mv_fstore(dst, flt_value(ns % 1000000000 == 0 ? (double)(ns / 1000000000) : (double)ns / 1e9));
          } else {
            mv_fstore(dst, flt_value((double)(x->sec - y->sec) + (tv_fd(x) - tv_fd(y))));
          }
        }
        return;
      }
      {
        TV d = tv_of_num(b);
        TV v = tv_add(t->v, op == MRBBC_OP_ADD ? d : tv_neg(d));
        mv_fstore(dst, time_value(v, t->mode, t->off));
      }
      return;
    case MRBBC_OP_EQ: mv_fstore(dst, bool_value(time_eq_values(a, b))); return;
    case MRBBC_OP_NEQ: mv_fstore(dst, bool_value(!time_eq_values(a, b))); return;
    case MRBBC_OP_CMP:
      if (tag_of(b) != MRBBC_TIME) { mv_fstore(dst, nil_value()); return; }
      mv_fstore(dst, int_value(tv_cmp(&t->v, &time_of(b)->v)));
      return;
    case MRBBC_OP_LT: case MRBBC_OP_LE: case MRBBC_OP_GT: case MRBBC_OP_GE:
      if (tag_of(b) != MRBBC_TIME) cmp_fail(a, b);
      mv_fstore(dst, bool_value(compare_result(op, tv_cmp(&t->v, &time_of(b)->v))));
      return;
    default: no_method(op_method(op), a);
  }
}

RT_SHARED uint64_t time_hash_code(const MV *v) {
  const TV *x = &time_of(v)->v;
  uint64_t h = (uint64_t)x->sec * 0x9E3779B97F4A7C15ull ^ (uint64_t)(uint32_t)x->nsec * 0xC2B2AE3D27D4EB4Full;
  if (x->kind != TF_NS) {
    double fd = x->fd;
    uint64_t bits;
    memcpy(&bits, &fd, sizeof bits);
    h ^= bits;
  }
  return h ^ (h >> 29);
}

/* the SEND0 builtins with a Time receiver (to_s, inspect, to_i, to_f, hash, to_a, min, dup, clone); 0 for the others */
RT_SHARED int time_send0(MV *dst, const MV *recv, int m) {
  const MTime *t = time_of(recv);
  switch (m) {
    case MRBBC_M_TO_S:
      mv_fstore(dst, time_format(t, t->mode == TM_UTC ? "%Y-%m-%d %H:%M:%S UTC" : "%Y-%m-%d %H:%M:%S %z",
                                        MRBBC_ENC_USASCII));
      return 1;
    case MRBBC_M_INSPECT: {
      Buf b = BUF_INIT;
      time_inspect_buf(&b, t);
      mv_fstore(dst, new_str_enc(MRBBC_ENC_USASCII, b.p, (long)b.n));
      buf_release(&b);
      return 1;
    }
    case MRBBC_M_TO_I: mv_fstore(dst, int_value(t->v.sec)); return 1;
    case MRBBC_M_TO_F: mv_fstore(dst, flt_value(tv_to_f(&t->v))); return 1;
    case MRBBC_M_HASH: mv_fstore(dst, int_value((int64_t)(time_hash_code(recv) >> 2))); return 1;
    case MRBBC_M_MIN: {
      TFields f;
      time_fields(t, &f);
      mv_fstore(dst, int_value(f.min));
      return 1;
    }
    case MRBBC_M_TO_A: {
      TFields f;
      MV r[2];
      MrbbcGCFrame frame;
      time_fields(t, &f);
      mrbbc_gc_enter(&frame, r, 2);
      mv_fstore(&r[0], new_ary_value(10));
      { MV x = int_value(f.sec); mrbbc_ary_push(&r[0], &x); }
      { MV x = int_value(f.min); mrbbc_ary_push(&r[0], &x); }
      { MV x = int_value(f.hour); mrbbc_ary_push(&r[0], &x); }
      { MV x = int_value(f.mday); mrbbc_ary_push(&r[0], &x); }
      { MV x = int_value(f.mon); mrbbc_ary_push(&r[0], &x); }
      mv_fstore(&r[1], int_value(f.year));
      mrbbc_ary_push(&r[0], &r[1]);
      { MV x = int_value(f.wday); mrbbc_ary_push(&r[0], &x); }
      { MV x = int_value(f.yday); mrbbc_ary_push(&r[0], &x); }
      { MV x = bool_value(f.isdst); mrbbc_ary_push(&r[0], &x); }
      mv_fstore(&r[1], f.zone_kind == 0 ? nil_value() : new_str_value(f.zone, (long)strlen(f.zone)));
      mrbbc_ary_push(&r[0], &r[1]);
      mv_fstore(dst, r[0]);
      mrbbc_gc_leave(&frame);
      return 1;
    }
    case MRBBC_M_DUP:
    case MRBBC_M_CLONE: {
      int frozen = m == MRBBC_M_CLONE && HDR(ptr_of(recv))->frozen;
      MV c = time_value(t->v, t->mode, t->off);
      if (frozen) HDR(ptr_of(&c))->frozen = 1;
      mv_fstore(dst, c);
      return 1;
    }
    default: return 0;
  }
}

/* Time's methods by name, for mrbbc_time_send (which answers eql?, Process.clock_gettime and File::Stat#ctime itself):
 * the class methods now, at, utc/gm and local/mktime, and a Time's methods; 0 when recv is neither Time nor a Time. */
RT_SHARED int time_send_gem(MV *dst, const MV *argv, long argc, long kw, const char *name) {
  const MV *recv = &argv[0];
  char msg[200];
  if (time_class_p(recv)) {
    if (strcmp(name, "now") == 0 && argc == 0) {
      MV in = time_kw_in(argv, argc, kw, 0);
      MTime tmp;
      tmp.v = time_now_tv();
      tmp.mode = TM_LOCAL;
      tmp.off = 0;
      time_set_zone(&tmp, &in);
      mv_fstore(dst, time_value(tmp.v, tmp.mode, tmp.off));
      return 1;
    }
    if (strcmp(name, "at") == 0) { time_s_at(dst, argv, argc, kw); return 1; }
    if (kw == 0 && (strcmp(name, "utc") == 0 || strcmp(name, "gm") == 0)) { time_s_utc_local(dst, argv, argc, 1); return 1; }
    if (kw == 0 && (strcmp(name, "local") == 0 || strcmp(name, "mktime") == 0)) { time_s_utc_local(dst, argv, argc, 0); return 1; }
    no_method(name, recv);
  }
  if (tag_of(recv) != MRBBC_TIME) return 0;
  {
    MTime *t = time_of(recv);
    TFields f;
    if (kw != 0) {
      snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %d)", argc + 1, 0);
      mrbbc_raise("ArgumentError", msg);
    }
    if (argc == 0) {
      static const char *const fields[] = {"year", "month", "mon", "day", "mday", "hour", "sec", "wday", "yday",
                                           "sunday?", "monday?", "tuesday?", "wednesday?", "thursday?", "friday?", "saturday?",
                                           "utc_offset", "gmt_offset", "gmtoff", "zone", "dst?", "isdst"};
      size_t k;
      for (k = 0; k < sizeof fields / sizeof fields[0]; k++) {
        if (strcmp(name, fields[k]) != 0) continue;
        time_fields(t, &f);
        switch (k) {
          case 0: mv_fstore(dst, int_value(f.year)); return 1;
          case 1: case 2: mv_fstore(dst, int_value(f.mon)); return 1;
          case 3: case 4: mv_fstore(dst, int_value(f.mday)); return 1;
          case 5: mv_fstore(dst, int_value(f.hour)); return 1;
          case 6: mv_fstore(dst, int_value(f.sec)); return 1;
          case 7: mv_fstore(dst, int_value(f.wday)); return 1;
          case 8: mv_fstore(dst, int_value(f.yday)); return 1;
          case 16: case 17: case 18: mv_fstore(dst, int_value(f.off)); return 1;
          case 19:
            mv_fstore(dst, f.zone_kind == 0 ? nil_value() : new_str_value(f.zone, (long)strlen(f.zone)));
            return 1;
          case 20: case 21: mv_fstore(dst, bool_value(f.isdst)); return 1;
          default: mv_fstore(dst, bool_value(f.wday == (int)(k - 9))); return 1;
        }
      }
      if (strcmp(name, "usec") == 0 || strcmp(name, "tv_usec") == 0) { mv_fstore(dst, int_value(t->v.nsec / 1000)); return 1; }
      if (strcmp(name, "nsec") == 0 || strcmp(name, "tv_nsec") == 0) { mv_fstore(dst, int_value(t->v.nsec)); return 1; }
      if (strcmp(name, "tv_sec") == 0) { mv_fstore(dst, int_value(t->v.sec)); return 1; }
      if (strcmp(name, "subsec") == 0) {
        if (t->v.kind == TF_NS && t->v.nsec == 0) { mv_fstore(dst, int_value(0)); return 1; }
      }
      if (strcmp(name, "subsec") == 0 || strcmp(name, "to_r") == 0) {
        if (t->v.kind == TF_AP) mrbbc_raise("NotImplementedError", "the Rational of an inexact Time fraction is not lowered yet");
        time_ratio(dst, name[0] == 't' ? t->v.sec : 0, t->v.nsec, t->v.kind == TF_DY ? t->v.fd : -1.0);
        return 1;
      }
      if (strcmp(name, "utc?") == 0 || strcmp(name, "gmt?") == 0) { mv_fstore(dst, bool_value(t->mode == TM_UTC)); return 1; }
      if (strcmp(name, "to_time") == 0) { mv_fstore(dst, *recv); return 1; }
      if (strcmp(name, "ctime") == 0 || strcmp(name, "asctime") == 0) {
        mv_fstore(dst, time_format(t, "%a %b %e %H:%M:%S %Y", MRBBC_ENC_USASCII));
        return 1;
      }
    }
    if (argc <= 1 && (strcmp(name, "iso8601") == 0 || strcmp(name, "xmlschema") == 0)) {
      mv_fstore(dst, time_xmlschema(t, argc == 1 ? &argv[1] : NULL));
      return 1;
    }
    if (argc == 1 && strcmp(name, "strftime") == 0) {
      const MV *fmt = &argv[1];
      Buf b = BUF_INIT;
      MV r;
      if (tag_of(fmt) != MRBBC_STR) {
        snprintf(msg, sizeof msg, "no implicit conversion of %s into String", class_name(fmt));
        mrbbc_raise("TypeError", msg);
      }
      time_fields(t, &f);
      if (!time_strftime(&b, str_of(fmt)->p, str_of(fmt)->len, t, &f)) {
        buf_release(&b);
        snprintf(msg, sizeof msg, "invalid format: %.*s", (int)(str_of(fmt)->len < 150 ? str_of(fmt)->len : 150), str_of(fmt)->p);
        mrbbc_raise("ArgumentError", msg);
      }
      r = new_str_enc(str_of(fmt)->enc, b.p ? b.p : "", (long)b.n);
      buf_release(&b);
      mv_fstore(dst, r);
      return 1;
    }
    if (argc <= 1 && (strcmp(name, "floor") == 0 || strcmp(name, "ceil") == 0 || strcmp(name, "round") == 0)) {
      mv_fstore(dst, time_round_impl(t, argc == 1 ? &argv[1] : NULL, name[0] == 'f' ? 1 : name[0] == 'c' ? 2 : 0));
      return 1;
    }
    if (argc == 0 && (strcmp(name, "utc") == 0 || strcmp(name, "gmtime") == 0)) {
      if (t->mode != TM_UTC) time_check_mutable(recv);
      t->mode = TM_UTC;
      t->off = 0;
      mv_fstore(dst, *recv);
      return 1;
    }
    if (argc == 0 && (strcmp(name, "getutc") == 0 || strcmp(name, "getgm") == 0)) {
      mv_fstore(dst, time_value(t->v, TM_UTC, 0));
      return 1;
    }
    if (argc <= 1 && strcmp(name, "localtime") == 0) {
      MTime tmp = *t;
      tmp.mode = TM_LOCAL;
      tmp.off = 0;
      if (argc == 1) time_set_zone(&tmp, &argv[1]);
      if (tmp.mode != t->mode || tmp.off != t->off) time_check_mutable(recv);
      *t = tmp;
      mv_fstore(dst, *recv);
      return 1;
    }
    if (argc <= 1 && strcmp(name, "getlocal") == 0) {
      MTime tmp = *t;
      tmp.mode = TM_LOCAL;
      tmp.off = 0;
      if (argc == 1) time_set_zone(&tmp, &argv[1]);
      mv_fstore(dst, time_value(tmp.v, tmp.mode, tmp.off));
      return 1;
    }
  }
  no_method(name, recv);
}

RT_SHARED int time_key_cmp(const MV *a, const MV *b) { return tv_cmp(&time_of(a)->v, &time_of(b)->v); }
RT_SHARED void time_alloc(MV *dst) { mv_fstore(dst, time_value(tv_ns(0, 0), TM_LOCAL, 0)); }
RT_SHARED void time_floor_ceil(MV *dst, const MV *recv, int mode) { mv_fstore(dst, time_round_impl(time_of(recv), NULL, mode)); }
/* the instance methods of a Time the runtime answers (respond_to?) */
RT_SHARED int time_responds(const char *name) {
  static const char *const names[] = {
      "year", "month", "mon", "day", "mday", "hour", "min", "sec", "usec", "tv_usec", "nsec", "tv_nsec", "tv_sec", "subsec",
      "wday", "yday", "zone", "utc_offset", "gmt_offset", "gmtoff", "utc?", "gmt?", "utc", "gmtime", "getutc", "getgm",
      "localtime", "getlocal", "iso8601", "xmlschema", "strftime", "to_s", "inspect", "to_a", "to_i", "to_f", "to_r", "hash",
      "eql?", "==", "<=>", "<", "<=", ">", ">=", "+", "-", "round", "floor", "ceil", "between?", "sunday?", "monday?",
      "tuesday?", "wednesday?", "thursday?", "friday?", "saturday?", "dst?", "isdst", "ctime", "asctime", "to_time"};
  size_t i;
  for (i = 0; i < sizeof names / sizeof names[0]; i++)
    if (strcmp(names[i], name) == 0) return 1;
  return 0;
}

