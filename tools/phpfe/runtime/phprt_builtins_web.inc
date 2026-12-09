/* The library a web application leans on (WordPress first): output buffering, headers (a CLI program's: none are
 * sent), streams and directory handles (resources), serialize/unserialize, dates, entities, slashes, and smaller
 * functions. Included in phprt.c after phprt_builtins_lib.inc. */
#include <dirent.h>
#include <glob.h>
#include <netdb.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <utime.h>
#include <wctype.h>

/* ---------------------------------------------------------------- resources */

static int64_t next_res_id = 1;

PRes *phprt_new_res(PV *dst, FILE *fp, void *dir) {
  PRes *r = xalloc(sizeof *r);
  memset(r, 0, sizeof *r);
  r->id = next_res_id++;
  r->type = "stream";
  r->fp = fp;
  r->dir = dir;
  dst->tag = PHP_RESOURCE;
  dst->pad = 0;
  dst->v = (int64_t)(intptr_t)r;
  return r;
}

/* STDIN, STDOUT and STDERR: resources 1, 2 and 3 */
void phprt_init_std_streams(void) {
  PV v = {0};
  phprt_new_res(&v, stdin, NULL)->std = 1;
  phprt_define("STDIN", &v);
  phprt_new_res(&v, stdout, NULL)->std = 1;
  phprt_define("STDOUT", &v);
  phprt_new_res(&v, stderr, NULL)->std = 1;
  phprt_define("STDERR", &v);
  next_res_id = 5; /* php's CLI holds one more (the script) before the program's first */
}

static PRes *stream_arg(PV *v, const char *fn) {
  const PV *d = deref(v);
  if (d->tag != PHP_RESOURCE)
    fatalf("TypeError", "%s(): Argument #1 ($stream) must be of type resource, %s given", fn, type_name(d));
  PRes *r = res_of(d);
  if (r->closed || (!r->fp && !r->dir) || (r->dir && !r->dir_kind))
    fatalf("TypeError", "%s(): supplied resource is not a valid stream resource", fn);
  return r;
}

static PRes *cur_dir; /* readdir() with no argument: the last opendir() */

static PRes *dir_arg(PV *args, int nargs, const char *fn) {
  if (nargs == 0) {
    if (!cur_dir) fatalf("TypeError", "%s(): No resource supplied", fn);
    return cur_dir;
  }
  const PV *d = deref(&args[0]);
  if (d->tag != PHP_RESOURCE || !res_of(d)->dir)
    fatalf("TypeError", "%s(): Argument #1 ($dir_handle) must be a valid Directory resource", fn);
  if (res_of(d)->closed) fatalf("TypeError", "%s(): supplied resource is not a valid Directory resource", fn);
  return res_of(d);
}

/* ---------------------------------------------------------------- output buffering */

static PStr *ob_run_cb(ObLevel *l, int mode) {
  PStr *content = new_str(l->b.p ? l->b.p : "", l->b.n);
  if (l->cb.tag == PHP_NULL || l->cb.tag == PHP_UNDEF) return content;
  if (!(l->flags & 1)) mode |= 1; /* PHP_OUTPUT_HANDLER_START */
  l->flags |= 1;
  PCall c;
  phprt_resolve_callable(&c, &l->cb);
  PV a[2], r;
  set_pstr(&a[0], content);
  set_long(&a[1], mode);
  int save = nobs;
  nobs = 0; /* the handler's own output: not into its buffer */
  (void)save;
  nobs = save - 1; /* into the level below */
  phprt_call(&c, &r, a, 2);
  nobs = save;
  const PV *d = deref(&r);
  if (d->tag == PHP_FALSE) return content;
  return to_str(d);
}

static void ob_clear(ObLevel *l) { l->b.n = 0; }

/* Ends the innermost buffer; FLUSH: its (handled) contents go to the level below. */
static void ob_end(int flush) {
  ObLevel *l = &obs[nobs - 1];
  PStr *out = ob_run_cb(l, flush ? 8 : (2 | 8));
  nobs--;
  if (flush) phprt_out(out->s, out->len);
  free(l->b.p);
  memset(l, 0, sizeof *l);
}

void phprt_ob_end_all(void) {
  while (nobs) ob_end(1);
}

static void ob_push(const PV *cb) {
  if (nobs == capobs) {
    capobs = capobs ? capobs * 2 : 8;
    obs = realloc(obs, sizeof(ObLevel) * (size_t)capobs);
  }
  ObLevel *l = &obs[nobs++];
  memset(l, 0, sizeof *l);
  if (cb) l->cb = pv_copy(cb);
  else set_null(&l->cb);
}

/* an mb_* function's encoding argument (at IDX) names a single-byte encoding: its characters are the bytes */
static int mb_bytewise(PV *args, int nargs, int idx) {
  if (nargs <= idx || deref(&args[idx])->tag == PHP_NULL) return 0;
  const char *e = to_str(deref(&args[idx]))->s;
  static const char *const single[] = {"8bit", "binary", "ascii", "us-ascii", "iso-8859-1", "latin1", "windows-1252",
                                       "cp1252"};
  for (size_t i = 0; i < sizeof single / sizeof single[0]; i++)
    if (!strcasecmp(e, single[i])) return 1;
  return 0;
}

static void headers_sent_warning(void) {
  warnf("Cannot modify header information - headers already sent by (output started at %s:%d)", output_file,
        output_line);
}

/* ---------------------------------------------------------------- serialize */

static int has_method(PClass *c, const char *lname) { return c->methods && arr_find_cstr(c->methods, lname) >= 0; }

static void ser(Buf *b, const PV *v0, int depth);

static void ser_str(Buf *b, const char *s, int64_t n) {
  char t[48];
  snprintf(t, sizeof t, "s:%lld:\"", (long long)n);
  buf_puts(b, t);
  buf_put(b, s, n);
  buf_puts(b, "\";");
}

static void ser_arr_body(Buf *b, PArr *a, int depth) {
  char t[48];
  int64_t live = 0;
  for (int64_t e = 0; e < a->n; e++) live += a->vals[e].tag != PHP_UNDEF;
  snprintf(t, sizeof t, "%lld:{", (long long)live);
  buf_puts(b, t);
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    if (a->keys[e].tag == PHP_LONG) {
      snprintf(t, sizeof t, "i:%lld;", (long long)a->keys[e].v);
      buf_puts(b, t);
    } else {
      ser_str(b, str(&a->keys[e])->s, str(&a->keys[e])->len);
    }
    ser(b, &a->vals[e], depth + 1);
  }
  buf_puts(b, "}");
}

static void ser(Buf *b, const PV *v0, int depth) {
  const PV *v = deref(v0);
  char t[64];
  switch (v->tag) {
    case PHP_NULL:
    case PHP_UNDEF: buf_puts(b, "N;"); return;
    case PHP_FALSE: buf_puts(b, "b:0;"); return;
    case PHP_TRUE: buf_puts(b, "b:1;"); return;
    case PHP_LONG: snprintf(t, sizeof t, "i:%lld;", (long long)v->v); buf_puts(b, t); return;
    case PHP_DOUBLE: {
      char d[40];
      fmt_double(dbl(v), 17, 1, d);
      buf_puts(b, "d:");
      buf_puts(b, d);
      buf_puts(b, ";");
      return;
    }
    case PHP_STRING: ser_str(b, str(v)->s, str(v)->len); return;
    case PHP_ARRAY: buf_puts(b, "a:"); ser_arr_body(b, arr(v), depth); return;
    case PHP_RESOURCE: buf_puts(b, "i:0;"); return;
    case PHP_OBJECT: break;
    default: buf_puts(b, "N;"); return;
  }
  PObj *o = obj(v);
  PClass *c = o->cls;
  if (c == phprt_closure_class || c->native == 1 || !strcmp(c->name->s, "Generator"))
    fatalf("Exception", "Serialization of '%s' is not allowed", c->name->s);
  if (c->flags & PHPCLASS_ENUM) {
    int64_t ne = arr_find_cstr(o->props, "name");
    PStr *cn = to_str(&o->props->vals[ne]);
    Buf x = {0};
    buf_puts(&x, c->name->s);
    buf_puts(&x, ":");
    buf_put(&x, cn->s, cn->len);
    snprintf(t, sizeof t, "E:%lld:\"", (long long)x.n);
    buf_puts(b, t);
    buf_put(b, x.p, x.n);
    buf_puts(b, "\";");
    free(x.p);
    return;
  }
  snprintf(t, sizeof t, "O:%lld:\"", (long long)c->name->len);
  buf_puts(b, t);
  buf_put(b, c->name->s, c->name->len);
  buf_puts(b, "\":");
  PV self = {0};
  set_pobj(&self, o);
  PCall call;
  if (has_method(c, "__serialize")) {
    PV r = {0};
    phprt_resolve_method(&call, &self, "__serialize", NULL);
    phprt_call(&call, &r, NULL, 0);
    const PV *d = deref(&r);
    if (d->tag != PHP_ARRAY) fatalf("TypeError", "%s::__serialize() must return an array", c->name->s);
    ser_arr_body(b, arr(d), depth);
    return;
  }
  PArr *props = obj_props_array(o, NULL, 1);
  if (has_method(c, "__sleep")) {
    PV r = {0};
    phprt_resolve_method(&call, &self, "__sleep", NULL);
    phprt_call(&call, &r, NULL, 0);
    const PV *d = deref(&r);
    if (d->tag != PHP_ARRAY) {
      warnf("serialize(): __sleep should return an array only containing the names of instance-variables to serialize");
      buf_puts(b, "0:{}");
      return;
    }
    PArr *names = arr(d), *sel = new_arr(names->n + 1);
    for (int64_t e = 0; e < names->n; e++) {
      if (names->vals[e].tag == PHP_UNDEF) continue;
      PStr *nm = to_str(&names->vals[e]);
      int64_t f = arr_find_cstr(props, nm->s);
      if (f < 0) {
        /* a private or protected one: its mangled name */
        for (int64_t g = 0; g < props->n && f < 0; g++) {
          PStr *k = to_str(&props->keys[g]);
          if (k->len > 0 && k->s[0] == 0) {
            const char *z = memchr(k->s + 1, 0, (size_t)(k->len - 1));
            if (z && !strcmp(z + 1, nm->s)) f = g;
          }
        }
      }
      if (f < 0) {
        warnf("serialize(): \"%s\" returned as member variable from __sleep() but does not exist", nm->s);
        continue;
      }
      *arr_lookup_w(sel, &props->keys[f]) = pv_copy(&props->vals[f]);
    }
    props = sel;
  }
  ser_arr_body(b, props, depth);
}

/* ---- unserialize */
typedef struct {
  const char *s, *p, *e;
  int err;
} Unser;

static int unser_long(Unser *u, char end, int64_t *out) {
  const char *q = u->p;
  int neg = 0;
  if (q < u->e && (*q == '-' || *q == '+')) neg = *q++ == '-';
  if (q >= u->e || !isdigit((unsigned char)*q)) return 0;
  int64_t v = 0;
  while (q < u->e && isdigit((unsigned char)*q)) v = v * 10 + (*q++ - '0');
  if (q >= u->e || *q != end) return 0;
  *out = neg ? -v : v;
  u->p = q + 1;
  return 1;
}

static int unser(Unser *u, PV *out);
/* unserialize() of S (Reflection's arrays) */
int phprt_unserialize(const char *s, int64_t len, PV *out) {
  Unser u = {s, s, s + len, 0};
  set_null(out);
  return unser(&u, out);
}

static int unser_props(Unser *u, PArr *a, int64_t n) {
  for (int64_t i = 0; i < n; i++) {
    PV k = {0}, v = {0};
    if (!unser(u, &k) || (k.tag != PHP_LONG && k.tag != PHP_STRING)) return 0;
    if (!unser(u, &v)) return 0;
    *arr_lookup_w(a, &k) = v;
  }
  if (u->p >= u->e || *u->p != '}') return 0;
  u->p++;
  return 1;
}

static int unser(Unser *u, PV *out) {
  if (u->e - u->p < 2) return 0;
  char t = *u->p;
  if (t == 'N') {
    if (u->p[1] != ';') return 0;
    u->p += 2;
    set_null(out);
    return 1;
  }
  if (u->p[1] != ':') return 0;
  u->p += 2;
  int64_t n;
  switch (t) {
    case 'b':
      if (!unser_long(u, ';', &n) || (n != 0 && n != 1)) return 0;
      set_bool(out, (int)n);
      return 1;
    case 'i':
      if (!unser_long(u, ';', &n)) return 0;
      set_long(out, n);
      return 1;
    case 'd': {
      const char *semi = memchr(u->p, ';', (size_t)(u->e - u->p));
      if (!semi) return 0;
      char buf[64];
      size_t len = (size_t)(semi - u->p);
      if (len >= sizeof buf) return 0;
      memcpy(buf, u->p, len);
      buf[len] = 0;
      double d;
      if (!strcmp(buf, "INF")) d = INFINITY;
      else if (!strcmp(buf, "-INF")) d = -INFINITY;
      else if (!strcmp(buf, "NAN")) d = NAN;
      else {
        char *end;
        d = strtod(buf, &end);
        if (*end) return 0;
      }
      set_double(out, d);
      u->p = semi + 1;
      return 1;
    }
    case 's': {
      if (!unser_long(u, ':', &n) || n < 0) return 0;
      if (u->e - u->p < n + 3 || *u->p != '"' || u->p[n + 1] != '"' || u->p[n + 2] != ';') return 0;
      set_pstr(out, new_str(u->p + 1, n));
      u->p += n + 3;
      return 1;
    }
    case 'a': {
      if (!unser_long(u, ':', &n) || n < 0 || u->p >= u->e || *u->p != '{') return 0;
      u->p++;
      PArr *a = new_arr(n + 1);
      if (!unser_props(u, a, n)) return 0;
      set_parr(out, a);
      return 1;
    }
    case 'E': {
      if (!unser_long(u, ':', &n) || n < 0) return 0;
      if (u->e - u->p < n + 3 || *u->p != '"' || u->p[n + 1] != '"' || u->p[n + 2] != ';') return 0;
      const char *s = u->p + 1, *colon = memchr(s, ':', (size_t)n);
      if (!colon) return 0;
      PClass *c = load_class(s, colon - s);
      if (!c || !(c->flags & PHPCLASS_ENUM)) return 0;
      PStr *cn = new_str(colon + 1, n - (colon - s) - 1);
      int64_t f = c->cases ? arr_find_cstr(c->cases, cn->s) : -1;
      if (f < 0) return 0;
      *out = pv_copy(&c->cases->vals[f]);
      u->p += n + 3;
      return 1;
    }
    case 'O': {
      if (!unser_long(u, ':', &n) || n < 0) return 0;
      if (u->e - u->p < n + 2 || *u->p != '"' || u->p[n + 1] != '"' || u->p[n + 2] != ':') return 0;
      const char *cn = u->p + 1;
      u->p += n + 3;
      int64_t np;
      if (!unser_long(u, ':', &np) || np < 0 || u->p >= u->e || *u->p != '{') return 0;
      u->p++;
      PClass *c = load_class(cn, n);
      if (!c) c = find_class("__PHP_Incomplete_Class", 22);
      if (!c) c = find_class("stdClass", 8);
      PArr *data = new_arr(np + 1);
      if (!unser_props(u, data, np)) return 0;
      PObj *o = new_obj(c);
      PV self = {0};
      set_pobj(&self, o);
      if (has_method(c, "__unserialize")) {
        PCall call;
        PV a = {0}, r = {0};
        set_parr(&a, data);
        phprt_resolve_method(&call, &self, "__unserialize", NULL);
        phprt_call(&call, &r, &a, 1);
      } else {
        for (int64_t e = 0; e < data->n; e++) {
          if (data->vals[e].tag == PHP_UNDEF) continue;
          PStr *k = to_str(&data->keys[e]);
          const char *nm = k->s;
          if (k->len > 0 && k->s[0] == 0) {
            const char *z = memchr(k->s + 1, 0, (size_t)(k->len - 1));
            if (z) nm = z + 1;
          }
          PStr *name = cstr(nm);
          const PProp *pi = obj_prop_info(o, name);
          PV *slot = arr_set_cstr(o->props, pi ? pi->key->s : nm);
          *slot = data->vals[e];
        }
        if (has_method(c, "__wakeup")) {
          PCall call;
          PV r = {0};
          phprt_resolve_method(&call, &self, "__wakeup", NULL);
          phprt_call(&call, &r, NULL, 0);
        }
      }
      set_pobj(out, o);
      return 1;
    }
    default: return 0;
  }
}

/* ---------------------------------------------------------------- dates */

static const char *cur_tz(void) {
  int64_t e = ini ? arr_find_cstr(ini, "date.timezone") : -1;
  if (e >= 0 && to_str(&ini->vals[e])->len) return to_str(&ini->vals[e])->s;
  return "UTC";
}

static void use_tz(int gmt) {
  static char cur[128];
  const char *want = gmt ? "UTC" : cur_tz();
  if (strcmp(cur, want) != 0) {
    snprintf(cur, sizeof cur, "%s", want);
    setenv("TZ", want, 1);
    tzset();
  }
}

static void break_time(int64_t ts, int gmt, struct tm *tm) {
  time_t t = (time_t)ts;
  use_tz(gmt);
  if (gmt) gmtime_r(&t, tm);
  else localtime_r(&t, tm);
}

static int iso_week(const struct tm *tm, int *year) {
  int wday = (tm->tm_wday + 6) % 7; /* Monday 0 */
  int yday = tm->tm_yday;
  int y = tm->tm_year + 1900;
  int w = (yday - wday + 10) / 7;
  if (w < 1) {
    y--;
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    int pyday = yday + 365 + leap;
    w = (pyday - wday + 10) / 7;
  } else {
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (w == 53 && (yday - wday) >= (365 + leap) - 3) {
      w = 1;
      y++;
    }
  }
  *year = y;
  return w;
}

static PStr *format_date(PStr *f, int64_t ts, int gmt) {
  static const char *days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  static const char *months[] = {"January", "February", "March", "April", "May", "June",
                                 "July", "August", "September", "October", "November", "December"};
  struct tm tm;
  break_time(ts, gmt, &tm);
  long off = gmt ? 0 : tm.tm_gmtoff;
  const char *zone = gmt ? "GMT" : tm.tm_zone;
  if (!gmt && !strcmp(cur_tz(), "UTC")) zone = "UTC";
  Buf b = {0};
  char t[64];
  for (int64_t i = 0; i < f->len; i++) {
    char c = f->s[i];
    t[0] = 0;
    switch (c) {
      case 'd': snprintf(t, sizeof t, "%02d", tm.tm_mday); break;
      case 'D': snprintf(t, sizeof t, "%.3s", days[tm.tm_wday]); break;
      case 'j': snprintf(t, sizeof t, "%d", tm.tm_mday); break;
      case 'l': snprintf(t, sizeof t, "%s", days[tm.tm_wday]); break;
      case 'N': snprintf(t, sizeof t, "%d", tm.tm_wday ? tm.tm_wday : 7); break;
      case 'S': {
        int d = tm.tm_mday;
        const char *s = (d % 10 == 1 && d != 11) ? "st" : (d % 10 == 2 && d != 12) ? "nd" : (d % 10 == 3 && d != 13) ? "rd" : "th";
        snprintf(t, sizeof t, "%s", s);
        break;
      }
      case 'w': snprintf(t, sizeof t, "%d", tm.tm_wday); break;
      case 'z': snprintf(t, sizeof t, "%d", tm.tm_yday); break;
      case 'W': {
        int y;
        snprintf(t, sizeof t, "%02d", iso_week(&tm, &y));
        break;
      }
      case 'o': {
        int y;
        iso_week(&tm, &y);
        snprintf(t, sizeof t, "%d", y);
        break;
      }
      case 'F': snprintf(t, sizeof t, "%s", months[tm.tm_mon]); break;
      case 'M': snprintf(t, sizeof t, "%.3s", months[tm.tm_mon]); break;
      case 'm': snprintf(t, sizeof t, "%02d", tm.tm_mon + 1); break;
      case 'n': snprintf(t, sizeof t, "%d", tm.tm_mon + 1); break;
      case 't': {
        static const int ml[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        int y = tm.tm_year + 1900, leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
        snprintf(t, sizeof t, "%d", ml[tm.tm_mon] + (tm.tm_mon == 1 && leap));
        break;
      }
      case 'L': {
        int y = tm.tm_year + 1900;
        snprintf(t, sizeof t, "%d", (y % 4 == 0 && y % 100 != 0) || y % 400 == 0);
        break;
      }
      case 'Y': snprintf(t, sizeof t, "%d", tm.tm_year + 1900); break;
      case 'y': snprintf(t, sizeof t, "%02d", (tm.tm_year + 1900) % 100); break;
      case 'a': snprintf(t, sizeof t, "%s", tm.tm_hour < 12 ? "am" : "pm"); break;
      case 'A': snprintf(t, sizeof t, "%s", tm.tm_hour < 12 ? "AM" : "PM"); break;
      case 'B': {
        int64_t s = ((ts + 3600) % 86400 + 86400) % 86400;
        snprintf(t, sizeof t, "%03d", (int)(s * 10 / 864));
        break;
      }
      case 'g': snprintf(t, sizeof t, "%d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12); break;
      case 'G': snprintf(t, sizeof t, "%d", tm.tm_hour); break;
      case 'h': snprintf(t, sizeof t, "%02d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12); break;
      case 'H': snprintf(t, sizeof t, "%02d", tm.tm_hour); break;
      case 'i': snprintf(t, sizeof t, "%02d", tm.tm_min); break;
      case 's': snprintf(t, sizeof t, "%02d", tm.tm_sec); break;
      case 'u': snprintf(t, sizeof t, "000000"); break;
      case 'v': snprintf(t, sizeof t, "000"); break;
      case 'e': snprintf(t, sizeof t, "%s", gmt ? "UTC" : cur_tz()); break;
      case 'I': snprintf(t, sizeof t, "%d", gmt ? 0 : tm.tm_isdst > 0); break;
      case 'O':
      case 'P':
      case 'p': {
        if (c == 'p' && off == 0) {
          snprintf(t, sizeof t, "Z");
          break;
        }
        long a = off < 0 ? -off : off;
        snprintf(t, sizeof t, c == 'O' ? "%c%02ld%02ld" : "%c%02ld:%02ld", off < 0 ? '-' : '+', a / 3600, a % 3600 / 60);
        break;
      }
      case 'T': snprintf(t, sizeof t, "%s", zone); break;
      case 'Z': snprintf(t, sizeof t, "%ld", off); break;
      case 'c': {
        long a = off < 0 ? -off : off;
        snprintf(t, sizeof t, "%04d-%02d-%02dT%02d:%02d:%02d%c%02ld:%02ld", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec, off < 0 ? '-' : '+', a / 3600, a % 3600 / 60);
        break;
      }
      case 'r': {
        long a = off < 0 ? -off : off;
        snprintf(t, sizeof t, "%.3s, %02d %.3s %04d %02d:%02d:%02d %c%02ld%02ld", days[tm.tm_wday], tm.tm_mday,
                 months[tm.tm_mon], tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec, off < 0 ? '-' : '+', a / 3600,
                 a % 3600 / 60);
        break;
      }
      case 'U': snprintf(t, sizeof t, "%lld", (long long)ts); break;
      case '\\':
        if (i + 1 < f->len) i++;
        buf_put(&b, &f->s[i], 1);
        continue;
      default: buf_put(&b, &c, 1); continue;
    }
    buf_puts(&b, t);
  }
  return buf_str(&b);
}

static int64_t make_time(struct tm *tm, int gmt) {
  use_tz(gmt);
  tm->tm_isdst = -1;
  return gmt ? (int64_t)timegm(tm) : (int64_t)mktime(tm);
}

static int unit_of(const char *w, size_t n, int *field, int *mult) {
  static const struct { const char *name; int field, mult; } units[] = {
      {"sec", 0, 1}, {"secs", 0, 1}, {"second", 0, 1}, {"seconds", 0, 1}, {"min", 1, 1}, {"mins", 1, 1},
      {"minute", 1, 1}, {"minutes", 1, 1}, {"hour", 2, 1}, {"hours", 2, 1}, {"day", 3, 1}, {"days", 3, 1},
      {"week", 3, 7}, {"weeks", 3, 7}, {"fortnight", 3, 14}, {"fortnights", 3, 14}, {"month", 4, 1},
      {"months", 4, 1}, {"year", 5, 1}, {"years", 5, 1}};
  for (size_t i = 0; i < sizeof units / sizeof units[0]; i++)
    if (strlen(units[i].name) == n && !strncmp(units[i].name, w, n)) {
      *field = units[i].field;
      *mult = units[i].mult;
      return 1;
    }
  return 0;
}

/* A word of LEN letters at W from TABLE (each name, or its first three letters, or a longer prefix): its index or -1. */
static int word_in(const char *w, size_t len, const char *const *table, int n) {
  if (len < 3) return -1;
  for (int i = 0; i < n; i++) {
    size_t tl = strlen(table[i]);
    if (len == tl && !strncmp(w, table[i], len)) return i;
    if (len == 3 && !strncmp(w, table[i], 3)) return i;
  }
  return -1;
}
static const char *const tm_months[] = {"january", "february", "march", "april", "may", "june", "july", "august",
                                        "september", "october", "november", "december"};
static const char *const tm_days[] = {"sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};
static int month_word(const char *w, size_t len) {
  if (len == 4 && !strncmp(w, "sept", 4)) return 8;
  return word_in(w, len, tm_months, 12);
}
static int day_word(const char *w, size_t len) {
  if (len == 5 && !strncmp(w, "wednes", 5)) return 3;
  if (len == 4 && !strncmp(w, "thur", 4)) return 4;
  if (len == 5 && !strncmp(w, "thurs", 5)) return 4;
  return word_in(w, len, tm_days, 7);
}
/* first .. twelfth, next, last, previous, this: the number, or 0 with *OK 0 */
static int ordinal_word(const char *w, size_t len, int *ok) {
  static const char *const words[] = {"first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth",
                                      "ninth", "tenth", "eleventh", "twelfth"};
  *ok = 1;
  for (int i = 0; i < 12; i++)
    if (strlen(words[i]) == len && !strncmp(w, words[i], len)) return i + 1;
  if (len == 4 && !strncmp(w, "next", 4)) return 1;
  if ((len == 4 && !strncmp(w, "last", 4)) || (len == 8 && !strncmp(w, "previous", 8))) return -1;
  if (len == 4 && !strncmp(w, "this", 4)) return 0;
  *ok = 0;
  return 0;
}
static void tm_norm(struct tm *tm) {
  time_t w = timegm(tm);
  gmtime_r(&w, tm);
}
static int tm_days_in_month(int year, int mon) {
  static const int dm[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int y = year + 1900;
  return dm[mon] + (mon == 1 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0));
}

/* strtotime: absolute dates (YYYY-MM-DD[ T]HH:MM[:SS][Z|+hh:mm], @ts, month names with a day and a year), times,
 * now/today/midnight/noon/tomorrow/yesterday, weekday names (next/last/this), relative parts ("+1 day", "2 weeks
 * ago", "next month", "this week" on its Monday), "first/last day of ...", "third friday of ...". Anything else is
 * false. The wall clock is worked in UTC fields, then made a moment in the zone. */
static int parse_time(const char *s0, int64_t base, int64_t *out) {
  char *s = xalloc(strlen(s0) + 1);
  size_t n = 0;
  for (const char *p = s0; *p; p++) s[n++] = (char)tolower((unsigned char)*p);
  s[n] = 0;
  const char *p = s;
  while (isspace((unsigned char)*p)) p++;
  if (*p == '@') {
    char *end;
    long long v = strtoll(p + 1, &end, 10);
    while (isspace((unsigned char)*end)) end++;
    int bad = *end || end == p + 1;
    free(s);
    if (bad) return 0;
    *out = v;
    return 1;
  }
  struct tm tm;
  break_time(base, 0, &tm);
  int gmt = 0, have_off = 0;
  long off = 0;
  int rel[6] = {0};
  int wd = -1, wd_mode = 0;           /* a weekday: 0 this or the next, 1 strictly after, -1 strictly before */
  int week_monday = 0;                /* this/next/last week: its Monday */
  int day_of = 0;                     /* first (1) or last (-1) day of */
  int nth = 0, nth_wd = -1;           /* the NTH (-1 last) weekday NTH_WD of the month */
#define FAIL() do { free(s); return 0; } while (0)
#define WORD_END(q) while (isalpha((unsigned char)*(q))) (q)++
  while (*p) {
    while (isspace((unsigned char)*p) || *p == ',') p++;
    if (!*p) break;
    int y, mo, d, h, mi, sec, k;
    if (sscanf(p, "%4d-%2d-%2d%n", &y, &mo, &d, &k) == 3 && k == 10) {
      tm.tm_year = y - 1900;
      tm.tm_mon = mo - 1;
      tm.tm_mday = d;
      tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
      p += k;
      if (*p == 't' || *p == ' ') {
        const char *q = p + 1;
        if (sscanf(q, "%2d:%2d%n", &h, &mi, &k) == 2) {
          tm.tm_hour = h;
          tm.tm_min = mi;
          q += k;
          if (sscanf(q, ":%2d%n", &sec, &k) == 1) {
            tm.tm_sec = sec;
            q += k;
            if (*q == '.')
              for (q++; isdigit((unsigned char)*q); q++);
          }
          p = q;
        }
      }
      if (*p == 'z') {
        gmt = 1;
        p++;
      } else if ((*p == '+' || *p == '-') && isdigit((unsigned char)p[1])) {
        int oh, om = 0;
        if (sscanf(p + 1, "%2d:%2d%n", &oh, &om, &k) == 2 || sscanf(p + 1, "%2d%2d%n", &oh, &om, &k) == 2 ||
            sscanf(p + 1, "%2d%n", &oh, &k) == 1) {
          off = (oh * 3600 + om * 60) * (*p == '-' ? -1 : 1);
          have_off = 1;
          p += 1 + k;
        }
      }
      continue;
    }
    if (sscanf(p, "%2d:%2d%n", &h, &mi, &k) == 2) {
      tm.tm_hour = h;
      tm.tm_min = mi;
      tm.tm_sec = 0;
      p += k;
      if (sscanf(p, ":%2d%n", &sec, &k) == 1) {
        tm.tm_sec = sec;
        p += k;
        if (*p == '.')
          for (p++; isdigit((unsigned char)*p); p++);
      }
      while (isspace((unsigned char)*p)) p++;
      if ((p[0] == 'a' || p[0] == 'p') && p[1] == 'm' && !isalpha((unsigned char)p[2])) {
        tm.tm_hour = tm.tm_hour % 12 + (p[0] == 'p' ? 12 : 0);
        p += 2;
      }
      if ((*p == '+' || *p == '-') && isdigit((unsigned char)p[1])) {
        int oh, om = 0;
        if (sscanf(p + 1, "%2d:%2d%n", &oh, &om, &k) == 2 || sscanf(p + 1, "%2d%2d%n", &oh, &om, &k) == 2) {
          off = (oh * 3600 + om * 60) * (*p == '-' ? -1 : 1);
          have_off = 1;
          p += 1 + k;
        }
      }
      continue;
    }
    if (isalpha((unsigned char)*p)) {
      const char *q = p;
      WORD_END(q);
      size_t len = (size_t)(q - p);
      if (len == 3 && !strncmp(p, "now", 3)) { p = q; continue; }
      if ((len == 5 && !strncmp(p, "today", 5)) || (len == 8 && !strncmp(p, "midnight", 8))) {
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        p = q;
        continue;
      }
      if (len == 4 && !strncmp(p, "noon", 4)) {
        tm.tm_hour = 12;
        tm.tm_min = tm.tm_sec = 0;
        p = q;
        continue;
      }
      if ((len == 8 && !strncmp(p, "tomorrow", 8)) || (len == 9 && !strncmp(p, "yesterday", 9))) {
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        tm.tm_mday += p[0] == 't' ? 1 : -1;
        p = q;
        continue;
      }
      if (len == 3 && (!strncmp(p, "utc", 3) || !strncmp(p, "gmt", 3))) {
        gmt = 1;
        p = q;
        continue;
      }
      int m = month_word(p, len);
      if (m >= 0) {
        /* MONTH [DAY[st]] [,] [YEAR] */
        tm.tm_mon = m;
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        p = q;
        while (*p == ' ' || *p == '.') p++;
        int got_day = 0;
        if (isdigit((unsigned char)*p)) {
          char *end;
          long v = strtol(p, &end, 10);
          if (end - p == 4) {
            tm.tm_year = (int)v - 1900;
            tm.tm_mday = 1;
            p = end;
            continue;
          }
          tm.tm_mday = (int)v;
          got_day = 1;
          p = end;
          if (isalpha((unsigned char)*p) && isalpha((unsigned char)p[1]) && !isalpha((unsigned char)p[2])) p += 2;
          while (*p == ' ' || *p == ',') p++;
          if (isdigit((unsigned char)*p)) {
            const char *r = p;
            long yv = strtol(p, &end, 10);
            if (end - r == 4 && *end != ':') {
              tm.tm_year = (int)yv - 1900;
              p = end;
            }
          }
        }
        (void)got_day;
        continue;
      }
      int dw = day_word(p, len);
      if (dw >= 0) {
        wd = dw;
        wd_mode = 0;
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        p = q;
        continue;
      }
      int ok;
      int ord = ordinal_word(p, len, &ok);
      if (ok) {
        const char *r = q;
        while (isspace((unsigned char)*r)) r++;
        const char *w = r;
        WORD_END(r);
        size_t wl = (size_t)(r - w);
        const char *after = r;
        while (isspace((unsigned char)*after)) after++;
        int has_of = !strncmp(after, "of", 2) && !isalpha((unsigned char)after[2]);
        if (wl == 3 && !strncmp(w, "day", 3) && has_of && (ord == 1 || ord == -1)) {
          day_of = ord;
          p = after + 2;
          continue;
        }
        int dw2 = day_word(w, wl);
        if (dw2 >= 0 && has_of) {
          nth = ord;
          nth_wd = dw2;
          p = after + 2;
          continue;
        }
        if (dw2 >= 0) {
          wd = dw2;
          wd_mode = ord > 0 ? 1 : ord < 0 ? -1 : 0;
          tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
          p = r;
          continue;
        }
        int field, mult;
        if (!unit_of(w, wl, &field, &mult)) FAIL();
        if (mult == 7 && (len == 4) && (!strncmp(p, "this", 4) || !strncmp(p, "next", 4) || !strncmp(p, "last", 4)))
          week_monday = 1;
        rel[field] += ord * mult;
        p = r;
        continue;
      }
      if (len == 3 && !strncmp(p, "ago", 3)) {
        for (int i = 0; i < 6; i++) rel[i] = -rel[i];
        p = q;
        continue;
      }
      FAIL();
    }
    /* a number: [+-]N unit [ago], or DAY[st] MONTH [YEAR] */
    {
      char *end;
      const char *q = p;
      long amount = strtol(q, &end, 10);
      if (end == q) FAIL();
      int signed_num = *q == '+' || *q == '-';
      q = end;
      if (!signed_num && isalpha((unsigned char)q[0]) && isalpha((unsigned char)q[1]) && !isalpha((unsigned char)q[2]) &&
          (!strncmp(q, "st", 2) || !strncmp(q, "nd", 2) || !strncmp(q, "rd", 2) || !strncmp(q, "th", 2)))
        q += 2;
      while (isspace((unsigned char)*q)) q++;
      const char *w = q;
      WORD_END(q);
      int m = signed_num ? -1 : month_word(w, (size_t)(q - w));
      if (m >= 0) {
        tm.tm_mday = (int)amount;
        tm.tm_mon = m;
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        while (*q == ' ' || *q == ',' || *q == '.') q++;
        if (isdigit((unsigned char)*q)) {
          long yv = strtol(q, &end, 10);
          if (end - q == 4 && *end != ':') {
            tm.tm_year = (int)yv - 1900;
            q = end;
          }
        }
        p = q;
        continue;
      }
      int field, mult;
      if (!unit_of(w, (size_t)(q - w), &field, &mult)) {
        if (!signed_num && end - p == 4 && q == w) { /* a year alone */
          tm.tm_year = (int)amount - 1900;
          p = end;
          continue;
        }
        FAIL();
      }
      rel[field] += (int)(amount * mult);
      p = q;
    }
  }
#undef FAIL
#undef WORD_END
  free(s);
  /* the relative parts, then the week's Monday, the weekday, the day of the month */
  tm.tm_sec += rel[0];
  tm.tm_min += rel[1];
  tm.tm_hour += rel[2];
  tm.tm_mday += rel[3];
  tm.tm_mon += rel[4];
  tm.tm_year += rel[5];
  tm_norm(&tm);
  if (week_monday) {
    tm.tm_mday -= (tm.tm_wday + 6) % 7;
    tm_norm(&tm);
  }
  if (wd >= 0) {
    int delta;
    if (week_monday) delta = (wd + 6) % 7; /* saturday this week: from that Monday */
    else if (wd_mode < 0) {
      delta = -((tm.tm_wday - wd + 7) % 7);
      if (delta == 0) delta = -7;
    } else {
      delta = (wd - tm.tm_wday + 7) % 7;
      if (delta == 0 && wd_mode > 0) delta = 7;
    }
    tm.tm_mday += delta;
    tm_norm(&tm);
  }
  if (day_of) {
    tm.tm_mday = day_of > 0 ? 1 : tm_days_in_month(tm.tm_year, tm.tm_mon);
  }
  if (nth_wd >= 0) {
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    if (nth > 0) {
      tm.tm_mday = 1;
      tm_norm(&tm);
      tm.tm_mday += (nth_wd - tm.tm_wday + 7) % 7 + (nth - 1) * 7;
    } else {
      tm.tm_mday = tm_days_in_month(tm.tm_year, tm.tm_mon);
      tm_norm(&tm);
      tm.tm_mday -= (tm.tm_wday - nth_wd + 7) % 7;
    }
    tm_norm(&tm);
  }
  if (have_off) {
    *out = make_time(&tm, 1) - off;
    return 1;
  }
  *out = make_time(&tm, gmt);
  return 1;
}

/* ---------------------------------------------------------------- entities */

static const struct { const char *name; unsigned cp; } entities[] = {
    {"nbsp", 0xA0}, {"iexcl", 0xA1}, {"cent", 0xA2}, {"pound", 0xA3}, {"curren", 0xA4}, {"yen", 0xA5},
    {"brvbar", 0xA6}, {"sect", 0xA7}, {"uml", 0xA8}, {"copy", 0xA9}, {"ordf", 0xAA}, {"laquo", 0xAB},
    {"not", 0xAC}, {"shy", 0xAD}, {"reg", 0xAE}, {"macr", 0xAF}, {"deg", 0xB0}, {"plusmn", 0xB1},
    {"sup2", 0xB2}, {"sup3", 0xB3}, {"acute", 0xB4}, {"micro", 0xB5}, {"para", 0xB6}, {"middot", 0xB7},
    {"cedil", 0xB8}, {"sup1", 0xB9}, {"ordm", 0xBA}, {"raquo", 0xBB}, {"frac14", 0xBC}, {"frac12", 0xBD},
    {"frac34", 0xBE}, {"iquest", 0xBF}, {"Agrave", 0xC0}, {"Aacute", 0xC1}, {"Acirc", 0xC2}, {"Atilde", 0xC3},
    {"Auml", 0xC4}, {"Aring", 0xC5}, {"AElig", 0xC6}, {"Ccedil", 0xC7}, {"Egrave", 0xC8}, {"Eacute", 0xC9},
    {"Ecirc", 0xCA}, {"Euml", 0xCB}, {"Igrave", 0xCC}, {"Iacute", 0xCD}, {"Icirc", 0xCE}, {"Iuml", 0xCF},
    {"ETH", 0xD0}, {"Ntilde", 0xD1}, {"Ograve", 0xD2}, {"Oacute", 0xD3}, {"Ocirc", 0xD4}, {"Otilde", 0xD5},
    {"Ouml", 0xD6}, {"times", 0xD7}, {"Oslash", 0xD8}, {"Ugrave", 0xD9}, {"Uacute", 0xDA}, {"Ucirc", 0xDB},
    {"Uuml", 0xDC}, {"Yacute", 0xDD}, {"THORN", 0xDE}, {"szlig", 0xDF}, {"agrave", 0xE0}, {"aacute", 0xE1},
    {"acirc", 0xE2}, {"atilde", 0xE3}, {"auml", 0xE4}, {"aring", 0xE5}, {"aelig", 0xE6}, {"ccedil", 0xE7},
    {"egrave", 0xE8}, {"eacute", 0xE9}, {"ecirc", 0xEA}, {"euml", 0xEB}, {"igrave", 0xEC}, {"iacute", 0xED},
    {"icirc", 0xEE}, {"iuml", 0xEF}, {"eth", 0xF0}, {"ntilde", 0xF1}, {"ograve", 0xF2}, {"oacute", 0xF3},
    {"ocirc", 0xF4}, {"otilde", 0xF5}, {"ouml", 0xF6}, {"divide", 0xF7}, {"oslash", 0xF8}, {"ugrave", 0xF9},
    {"uacute", 0xFA}, {"ucirc", 0xFB}, {"uuml", 0xFC}, {"yacute", 0xFD}, {"thorn", 0xFE}, {"yuml", 0xFF},
    {"OElig", 0x152}, {"oelig", 0x153}, {"Scaron", 0x160}, {"scaron", 0x161}, {"Yuml", 0x178}, {"fnof", 0x192},
    {"circ", 0x2C6}, {"tilde", 0x2DC}, {"ndash", 0x2013}, {"mdash", 0x2014}, {"lsquo", 0x2018}, {"rsquo", 0x2019},
    {"sbquo", 0x201A}, {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"bdquo", 0x201E}, {"dagger", 0x2020},
    {"Dagger", 0x2021}, {"bull", 0x2022}, {"hellip", 0x2026}, {"permil", 0x2030}, {"prime", 0x2032},
    {"Prime", 0x2033}, {"lsaquo", 0x2039}, {"rsaquo", 0x203A}, {"euro", 0x20AC}, {"trade", 0x2122},
    {"larr", 0x2190}, {"uarr", 0x2191}, {"rarr", 0x2192}, {"darr", 0x2193}, {"harr", 0x2194}, {"ensp", 0x2002},
    {"emsp", 0x2003}, {"thinsp", 0x2009}, {"zwnj", 0x200C}, {"zwj", 0x200D}, {"lrm", 0x200E}, {"rlm", 0x200F},
    {"minus", 0x2212}, {"infin", 0x221E}, {"ne", 0x2260}, {"le", 0x2264}, {"ge", 0x2265}};

static int put_utf8(char *o, unsigned cp) {
  if (cp < 0x80) { o[0] = (char)cp; return 1; }
  if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2; }
  if (cp < 0x10000) {
    o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | ((cp >> 6) & 63)); o[2] = (char)(0x80 | (cp & 63));
    return 3;
  }
  o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | ((cp >> 12) & 63)); o[2] = (char)(0x80 | ((cp >> 6) & 63));
  o[3] = (char)(0x80 | (cp & 63));
  return 4;
}

/* the code point of the UTF-8 sequence at S (its length in *N), or -1 */
static long get_utf8(const unsigned char *s, int64_t avail, int *n) {
  unsigned c = s[0];
  if (c < 0x80) { *n = 1; return c; }
  int len = c >= 0xF0 && c < 0xF5 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 0;
  if (!len || avail < len) return -1;
  long cp = c & (0x3F >> (len - 1));
  for (int i = 1; i < len; i++) {
    if ((s[i] & 0xC0) != 0x80) return -1;
    cp = cp << 6 | (s[i] & 63);
  }
  if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp < 0xE000)) return -1;
  *n = len;
  return cp;
}

/* &name; &#N; &#xH;: ALL: every named entity (html_entity_decode), else only the specialchars ones */
static PStr *decode_entities(PStr *s, int64_t flags, int all) {
  Buf b = {0};
  int html401 = (flags & 48) == 0;
  for (int64_t i = 0; i < s->len; i++) {
    if (s->s[i] != '&') {
      buf_put(&b, &s->s[i], 1);
      continue;
    }
    const char *semi = memchr(s->s + i, ';', (size_t)(s->len - i < 34 ? s->len - i : 34));
    if (!semi) {
      buf_puts(&b, "&");
      continue;
    }
    const char *nm = s->s + i + 1;
    int64_t nl = semi - nm;
    char o[8];
    int on = 0;
    if (nl >= 2 && nm[0] == '#') {
      long cp;
      char *end;
      if (nm[1] == 'x' || nm[1] == 'X') cp = strtol(nm + 2, &end, 16);
      else cp = strtol(nm + 1, &end, 10);
      if (end == semi && cp > 0 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp < 0xE000) && (all || cp == '\'' || cp == '"' || cp == '&' || cp == '<' || cp == '>')) {
        if (cp == '\'' && !(flags & 1)) on = 0;
        else if (cp == '"' && !(flags & 2)) on = 0;
        else on = put_utf8(o, (unsigned)cp);
      }
    } else if (nl == 3 && !strncmp(nm, "amp", 3)) {
      o[0] = '&';
      on = 1;
    } else if (nl == 2 && !strncmp(nm, "lt", 2)) {
      o[0] = '<';
      on = 1;
    } else if (nl == 2 && !strncmp(nm, "gt", 2)) {
      o[0] = '>';
      on = 1;
    } else if (nl == 4 && !strncmp(nm, "quot", 4)) {
      if (flags & 2) {
        o[0] = '"';
        on = 1;
      }
    } else if (nl == 4 && !strncmp(nm, "apos", 4)) {
      if ((flags & 1) && !html401) {
        o[0] = '\'';
        on = 1;
      }
    } else if (all) {
      for (size_t k = 0; k < sizeof entities / sizeof entities[0]; k++)
        if ((int64_t)strlen(entities[k].name) == nl && !strncmp(entities[k].name, nm, (size_t)nl)) {
          on = put_utf8(o, entities[k].cp);
          break;
        }
    }
    if (on) {
      buf_put(&b, o, on);
      i = semi - s->s;
    } else {
      buf_puts(&b, "&");
    }
  }
  return buf_str(&b);
}

/* ---------------------------------------------------------------- small helpers */

static int64_t utf8_len(PStr *s) {
  int64_t n = 0;
  for (int64_t i = 0; i < s->len; i++) n += ((unsigned char)s->s[i] & 0xC0) != 0x80;
  return n;
}

/* the byte offset of character CH (clamped) */
static int64_t utf8_offset(PStr *s, int64_t ch) {
  int64_t i = 0;
  while (i < s->len && ch > 0) {
    i++;
    while (i < s->len && ((unsigned char)s->s[i] & 0xC0) == 0x80) i++;
    ch--;
  }
  return i;
}

static unsigned case_map(unsigned cp, int upper) {
  if (cp < 0x80) return upper ? (unsigned)toupper((int)cp) : (unsigned)tolower((int)cp);
  if (upper) {
    if ((cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)) return cp - 0x20;
    if (cp == 0xFF) return 0x178;
    if (cp >= 0x100 && cp <= 0x17F && (cp & 1) && cp != 0x131 && cp != 0x138 && cp != 0x149 && cp != 0x17F) return cp - 1;
    if (cp >= 0x3B1 && cp <= 0x3C9 && cp != 0x3C2) return cp - 0x20;
    if (cp >= 0x430 && cp <= 0x44F) return cp - 0x20;
    if (cp >= 0x450 && cp <= 0x45F) return cp - 0x50;
  } else {
    if ((cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)) return cp + 0x20;
    if (cp == 0x178) return 0xFF;
    if (cp >= 0x100 && cp <= 0x17F && !(cp & 1) && cp != 0x130 && cp != 0x138) return cp + 1;
    if (cp >= 0x391 && cp <= 0x3A9) return cp + 0x20;
    if (cp >= 0x410 && cp <= 0x42F) return cp + 0x20;
    if (cp >= 0x400 && cp <= 0x40F) return cp + 0x50;
  }
  return cp;
}

static PStr *mb_case(PStr *s, int upper) {
  Buf b = {0};
  for (int64_t i = 0; i < s->len;) {
    int n;
    long cp = get_utf8((const unsigned char *)s->s + i, s->len - i, &n);
    if (cp < 0) {
      buf_put(&b, "?", 1);
      i++;
      continue;
    }
    char o[4];
    buf_put(&b, o, put_utf8(o, case_map((unsigned)cp, upper)));
    i += n;
  }
  return buf_str(&b);
}

static int valid_utf8(PStr *s) {
  for (int64_t i = 0; i < s->len;) {
    int n;
    if (get_utf8((const unsigned char *)s->s + i, s->len - i, &n) < 0) return 0;
    i += n;
  }
  return 1;
}

static void hmac(const char *algo, PStr *key, PStr *data, unsigned char *out, int *outlen) {
  int dl = !strcasecmp(algo, "md5") ? 16 : !strcasecmp(algo, "sha1") ? 20 : 32;
  unsigned char k[64] = {0}, kh[32];
  if (key->len > 64) {
    if (dl == 16) md5((const unsigned char *)key->s, (size_t)key->len, kh);
    else if (dl == 20) sha1((const unsigned char *)key->s, (size_t)key->len, kh);
    else sha256((const unsigned char *)key->s, (size_t)key->len, kh);
    memcpy(k, kh, (size_t)dl);
  } else {
    memcpy(k, key->s, (size_t)key->len);
  }
  unsigned char *in = xalloc((size_t)data->len + 64), inner[32];
  for (int i = 0; i < 64; i++) in[i] = k[i] ^ 0x36;
  memcpy(in + 64, data->s, (size_t)data->len);
  size_t il = (size_t)data->len + 64;
  if (dl == 16) md5(in, il, inner);
  else if (dl == 20) sha1(in, il, inner);
  else sha256(in, il, inner);
  free(in);
  unsigned char o2[64 + 32];
  for (int i = 0; i < 64; i++) o2[i] = k[i] ^ 0x5c;
  memcpy(o2 + 64, inner, (size_t)dl);
  if (dl == 16) md5(o2, (size_t)(64 + dl), out);
  else if (dl == 20) sha1(o2, (size_t)(64 + dl), out);
  else sha256(o2, (size_t)(64 + dl), out);
  *outlen = dl;
}

static PStr *read_file_all(const char *path, int *ok) {
  FILE *f = fopen(phprt_fs(path), "rb");
  if (!f) {
    *ok = 0;
    return NULL;
  }
  Buf b = {0};
  char t[8192];
  size_t n;
  while ((n = fread(t, 1, sizeof t, f)) > 0) buf_put(&b, t, (int64_t)n);
  fclose(f);
  *ok = 1;
  return buf_str(&b);
}

/* parse_str's key "a[b][]": the base, then the bracketed parts */
static void parse_str_pair(PArr *out, PStr *k, PV *v) {
  const char *lb = memchr(k->s, '[', (size_t)k->len);
  int64_t bl = lb ? lb - k->s : k->len;
  if (bl == 0) return;
  char *base = xalloc((size_t)bl + 1);
  for (int64_t i = 0; i < bl; i++) base[i] = (k->s[i] == '.' || k->s[i] == ' ') ? '_' : k->s[i];
  base[bl] = 0;
  /* an unclosed [ is a plain character (as _ in the base) */
  if (lb && !memchr(lb, ']', (size_t)(k->s + k->len - lb))) {
    PStr *whole = new_str(k->s, k->len);
    for (int64_t i = 0; i < whole->len; i++)
      if (whole->s[i] == '.' || whole->s[i] == ' ' || (whole->s[i] == '[' && i == bl)) whole->s[i] = '_';
    *arr_set_cstr(out, whole->s) = *v;
    free(base);
    return;
  }
  PV key = {0};
  set_pstr(&key, cstr(base));
  free(base);
  PArr *cur = out;
  const char *p = lb;
  PV *slot = NULL;
  PV nk = norm_key(&key);
  if (!p) {
    *arr_lookup_w(cur, &nk) = *v;
    return;
  }
  slot = arr_lookup_w(cur, &nk);
  while (p && p < k->s + k->len && *p == '[') {
    const char *rb = memchr(p, ']', (size_t)(k->s + k->len - p));
    if (!rb) break;
    if (slot->tag != PHP_ARRAY) set_parr(slot, new_arr(4));
    cur = separate(slot);
    if (rb == p + 1) {
      slot = arr_append(cur);
    } else {
      PV sk = {0};
      set_pstr(&sk, new_str(p + 1, rb - p - 1));
      PV nk2 = norm_key(&sk);
      slot = arr_lookup_w(cur, &nk2);
    }
    p = rb + 1;
  }
  *slot = *v;
}

static int filter_flags(PV *args, int nargs, PV **opts) {
  *opts = NULL;
  if (nargs < 3) return 0;
  const PV *o = deref(&args[2]);
  if (o->tag == PHP_LONG) return (int)o->v;
  if (o->tag != PHP_ARRAY) return 0;
  int flags = 0;
  int64_t e = arr_find_cstr(arr(o), "flags");
  if (e >= 0) flags = (int)get_long(&arr(o)->vals[e]);
  e = arr_find_cstr(arr(o), "options");
  if (e >= 0) *opts = &arr(o)->vals[e];
  return flags;
}

static const PV *filter_opt(PV *opts, const char *name) {
  if (!opts || deref(opts)->tag != PHP_ARRAY) return NULL;
  int64_t e = arr_find_cstr(arr(deref(opts)), name);
  return e < 0 ? NULL : deref(&arr(deref(opts))->vals[e]);
}

enum {
  FILTER_IP_V4 = 1 << 20,
  FILTER_IP_V6 = 1 << 21,
  FILTER_IP_NO_RESERVED = 1 << 22,
  FILTER_IP_NO_PRIVATE = 1 << 23,
  FILTER_IP_GLOBAL = 1 << 28,
};

/* Return the flags that reject each special-purpose range in PHP 8.3.6's IP filter. */
static int filter_ipv4_range(const unsigned char ip[4]) {
  const unsigned a = ip[0], b = ip[1], c = ip[2];
  if (a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168))
    return FILTER_IP_NO_PRIVATE | FILTER_IP_GLOBAL;
  if (a == 0 || a == 127 || (a == 169 && b == 254) || a >= 240)
    return FILTER_IP_NO_RESERVED | FILTER_IP_GLOBAL;
  if ((a == 100 && b >= 64 && b <= 127) ||
      (a == 192 && b == 0 && (c == 0 || c == 2)) ||
      (a == 198 && (b == 18 || b == 19 || (b == 51 && c == 100))) ||
      (a == 203 && b == 0 && c == 113))
    return FILTER_IP_GLOBAL;
  return 0;
}

static int filter_ipv6_range(const unsigned char ip[16], int dotted) {
  static const unsigned char zero[16] = {0};
  const unsigned a = ip[0] * 256u + ip[1], b = ip[2] * 256u + ip[3];
  /* PHP 8.3.6 classifies a dotted IPv4 suffix as mapped for the range checks. */
  if (dotted) return FILTER_IP_GLOBAL;
  if ((ip[0] & 0xfe) == 0xfc) return FILTER_IP_NO_PRIVATE | FILTER_IP_GLOBAL;
  if (!memcmp(ip, zero, 10) && ip[10] == 0xff && ip[11] == 0xff)
    return FILTER_IP_GLOBAL;
  if ((!memcmp(ip, zero, 15) && ip[15] <= 1) || a == 0x005f || a == 0x3ff3 ||
      (a >= 0xfe80 && a <= 0xfebf) ||
      (a == 0x2001 && (b == 0x0db8 || (b >= 0x0010 && b <= 0x001f))))
    return FILTER_IP_NO_RESERVED | FILTER_IP_GLOBAL;
  if ((a == 0x0100 && !memcmp(ip + 2, zero, 6)) ||
      (a == 0x2001 && b <= 0x01ff))
    return FILTER_IP_GLOBAL;
  return 0;
}

static int filter_valid_ip(const PStr *s, int flags) {
  if (memchr(s->s, '\0', s->len)) return 0;
  const int family = flags & (FILTER_IP_V4 | FILTER_IP_V6);
  unsigned char ip[16];
  if (family != FILTER_IP_V6 && inet_pton(AF_INET, s->s, ip) == 1)
    return !(flags & filter_ipv4_range(ip));
  if (family != FILTER_IP_V4 && inet_pton(AF_INET6, s->s, ip) == 1)
    return !(flags & filter_ipv6_range(ip, strchr(s->s, '.') != NULL));
  return 0;
}

static int filter_valid_domain(const PStr *s, int hostname) {
  size_t len = s->len;
  if (len > 0 && s->s[len - 1] == '.') len--;
  if (len > 253 || s->s[0] == '.' || (hostname && !isalnum((unsigned char)s->s[0])))
    return 0;
  size_t label_len = 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = s->s[i];
    if (c == '.') {
      if (s->s[i + 1] == '.' ||
          (hostname && (!isalnum((unsigned char)s->s[i - 1]) || !isalnum((unsigned char)s->s[i + 1]))))
        return 0;
      label_len = 0;
    } else if (++label_len > 63 || (hostname && !isalnum(c) && c != '-')) {
      return 0;
    }
  }
  return 1;
}

static int web_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    /* ---- output buffering */
    case B_OB_START: {
      const PV *cb = nargs > 0 ? deref(&args[0]) : NULL;
      if (cb && cb->tag != PHP_NULL) {
        PCall c;
        phprt_resolve_callable(&c, &args[0]);
      } else {
        cb = NULL;
      }
      ob_push(cb);
      obs[nobs - 1].chunk = nargs > 1 ? get_long(deref(&args[1])) : 0;
      set_bool(r, 1);
      return 1;
    }
    case B_OB_GET_STATUS: {
      /* the levels as php describes them: name, type (1 user), flags (stdflags, user, started), sizes */
      int full = nargs > 0 && phprt_truthy(deref(&args[0]));
      PArr *all = new_arr(nobs + 1);
      for (int i = full ? 0 : nobs - 1; i >= 0 && i < nobs; i++) {
        const PV *cb = &obs[i].cb;
        const char *nm = "default output handler";
        if (cb->tag == PHP_STRING) nm = str(cb)->s;
        else if (cb->tag == PHP_OBJECT) nm = "Closure::__invoke";
        int user = cb->tag != PHP_NULL;
        PArr *a = new_arr(8);
        set_pstr(arr_set_cstr(a, "name"), cstr(nm));
        set_long(arr_set_cstr(a, "type"), user);
        set_long(arr_set_cstr(a, "flags"), 0x70 | user | ((obs[i].flags & 1) ? 0x1000 : 0));
        set_long(arr_set_cstr(a, "level"), i);
        set_long(arr_set_cstr(a, "chunk_size"), obs[i].chunk);
        set_long(arr_set_cstr(a, "buffer_size"), obs[i].chunk > 1 ? (obs[i].chunk + 4095) / 4096 * 4096 : 16384);
        set_long(arr_set_cstr(a, "buffer_used"), obs[i].b.n);
        if (!full) {
          set_parr(r, a);
          return 1;
        }
        set_parr(arr_append(all), a);
      }
      set_parr(r, all);
      return 1;
    }
    case B_OB_GET_CONTENTS:
    case B_OB_GET_LENGTH:
      if (!nobs) set_bool(r, 0);
      else if (id == B_OB_GET_LENGTH) set_long(r, obs[nobs - 1].b.n);
      else set_pstr(r, new_str(obs[nobs - 1].b.p ? obs[nobs - 1].b.p : "", obs[nobs - 1].b.n));
      return 1;
    case B_OB_GET_CLEAN:
    case B_OB_GET_FLUSH: {
      if (!nobs) {
        if (id == B_OB_GET_FLUSH) noticef("ob_get_flush(): Failed to delete and flush buffer. No buffer to delete or flush");
        set_bool(r, 0);
        return 1;
      }
      PStr *c = new_str(obs[nobs - 1].b.p ? obs[nobs - 1].b.p : "", obs[nobs - 1].b.n);
      ob_end(id == B_OB_GET_FLUSH);
      set_pstr(r, c);
      return 1;
    }
    case B_OB_END_CLEAN:
    case B_OB_END_FLUSH:
      if (!nobs) {
        noticef(id == B_OB_END_CLEAN ? "ob_end_clean(): Failed to delete buffer. No buffer to delete"
                                          : "ob_end_flush(): Failed to delete and flush buffer. No buffer to delete or flush");
        set_bool(r, 0);
        return 1;
      }
      ob_end(id == B_OB_END_FLUSH);
      set_bool(r, 1);
      return 1;
    case B_OB_FLUSH:
    case B_OB_CLEAN: {
      if (!nobs) {
        noticef(id == B_OB_FLUSH ? "ob_flush(): Failed to flush buffer. No buffer to flush"
                                      : "ob_clean(): Failed to delete buffer. No buffer to delete");
        set_bool(r, 0);
        return 1;
      }
      ObLevel *l = &obs[nobs - 1];
      PStr *out = ob_run_cb(l, id == B_OB_FLUSH ? 4 : 2);
      ob_clear(l);
      if (id == B_OB_FLUSH) {
        nobs--;
        phprt_out(out->s, out->len);
        nobs++;
      }
      set_bool(r, 1);
      return 1;
    }
    case B_FLUSH: fflush(stdout); set_null(r); return 1;
    case B_OB_IMPLICIT_FLUSH: set_null(r); return 1;
    case B_OB_GET_LEVEL: set_long(r, nobs); return 1;
    case B_OB_LIST_HANDLERS: {
      PArr *a = new_arr(nobs + 1);
      for (int i = 0; i < nobs; i++) {
        const PV *cb = &obs[i].cb;
        const char *nm = "default output handler";
        if (cb->tag == PHP_STRING) nm = str(cb)->s;
        else if (cb->tag == PHP_OBJECT) nm = "Closure::__invoke";
        set_pstr(arr_append(a), cstr(nm));
      }
      set_parr(r, a);
      return 1;
    }
    /* ---- headers (a CLI program sends none; under --serve phprt_http.inc keeps them) */
    case B_HEADER:
    case B_HEADER_REMOVE:
      if (phprt_http_mode) return http_header_builtin(id, r, args, nargs);
      if (id == B_HEADER && phprt_output_started) headers_sent_warning();
      set_null(r);
      return 1;
    case B_HEADERS_SENT:
      if (phprt_output_started) {
        if (nargs > 0) set_pstr(W(&args[0]), cstr(output_file));
        if (nargs > 1) set_long(W(&args[1]), output_line);
      }
      set_bool(r, phprt_output_started);
      return 1;
    case B_HEADERS_LIST:
      if (phprt_http_mode) return http_header_builtin(id, r, args, nargs);
      set_parr(r, new_arr(1));
      return 1;
    case B_HTTP_RESPONSE_CODE: {
      if (phprt_http_mode) return http_header_builtin(id, r, args, nargs);
      static int64_t code;
      if (nargs > 0 && deref(&args[0])->tag != PHP_NULL) {
        if (code) set_long(r, code);
        else set_bool(r, 1);
        code = get_long(deref(&args[0]));
      } else if (code) {
        set_long(r, code);
      } else {
        set_bool(r, 0);
      }
      return 1;
    }
    case B_SETCOOKIE:
    case B_SETRAWCOOKIE:
      if (phprt_http_mode) return http_header_builtin(id, r, args, nargs);
      if (phprt_output_started) {
        headers_sent_warning();
        set_bool(r, 0);
      } else {
        set_bool(r, 1);
      }
      return 1;
    /* ---- streams */
    case B_FOPEN: {
      PStr *fn = to_str(deref(&args[0])), *mode = to_str(deref(&args[1]));
      FILE *f = NULL;
      int out_stream = 0;
      if (!strcasecmp(fn->s, "php://stdin")) f = stdin;
      else if (!strcasecmp(fn->s, "php://input")) f = php_input();
      else if (!strcasecmp(fn->s, "php://stdout")) f = stdout;
      else if (!strcasecmp(fn->s, "php://stderr")) f = stderr;
      else if (!strcasecmp(fn->s, "php://output")) {
        f = stdout;
        out_stream = 1;
      } else if (!strncasecmp(fn->s, "php://memory", 12) || !strncasecmp(fn->s, "php://temp", 10)) f = tmpfile();
      else {
        char m[8];
        snprintf(m, sizeof m, "%s", mode->s);
        /* php's x/c modes; b and t are no-ops */
        char *x = strchr(m, 'c');
        if (x) {
          *x = access(phprt_fs(fn->s), F_OK) == 0 ? 'r' : 'w';
          if (*x == 'r' && !strchr(m, '+')) strcat(m, "+");
        }
        f = fopen(phprt_fs(fn->s), m);
        if (!f) {
          warnf("fopen(%s): Failed to open stream: %s", fn->s, strerror(errno));
          set_bool(r, 0);
          return 1;
        }
      }
      PRes *res = phprt_new_res(r, f, NULL);
      res->std = f == stdin || f == stdout || f == stderr;
      res->dir_kind = out_stream ? 2 : 0;
      return 1;
    }
    case B_FCLOSE: {
      PRes *s = stream_arg(&args[0], "fclose");
      if (!s->std) fclose(s->fp);
      s->closed = 1;
      s->type = "Unknown";
      set_bool(r, 1);
      return 1;
    }
    case B_FWRITE:
    case B_FPUTS: {
      PRes *s = stream_arg(&args[0], id == B_FWRITE ? "fwrite" : "fputs");
      PStr *d = to_str(deref(&args[1]));
      int64_t n = d->len;
      if (nargs > 2 && deref(&args[2])->tag != PHP_NULL) {
        int64_t l = get_long(deref(&args[2]));
        if (l < n) n = l < 0 ? 0 : l;
      }
      if (s->dir_kind == 2) {
        phprt_out(d->s, n);
      } else {
        if (s->fp == stdout && !phprt_output_started && n > 0) {
          phprt_output_started = 1;
          output_file = phprt_file ? phprt_file : "";
          output_line = phprt_line;
        }
        n = (int64_t)fwrite(d->s, 1, (size_t)n, s->fp);
        if (s->fp == stderr) fflush(stderr);
      }
      set_long(r, n);
      return 1;
    }
    case B_FREAD: {
      PRes *s = stream_arg(&args[0], "fread");
      int64_t n = get_long(deref(&args[1]));
      if (n <= 0) fatalf("ValueError", "fread(): Argument #2 ($length) must be greater than 0");
      char *b = xalloc((size_t)n);
      size_t got;
      if (s->pipe) {
        /* a pipe gives what is there (php's non-blocking read), at least one byte or the end */
        ssize_t k = read(fileno(s->fp), b, (size_t)n);
        got = k > 0 ? (size_t)k : 0;
        if (k == 0) s->eof = 1;
        /* a socket's read that waited its timeout out (stream_set_timeout) */
        s->timed_out = k < 0 && s->sock && !s->nonblock && (errno == EAGAIN || errno == EWOULDBLOCK);
      } else {
        got = fread(b, 1, (size_t)n, s->fp);
      }
      set_pstr(r, new_str(b, (int64_t)got));
      free(b);
      return 1;
    }
    case B_FGETS: {
      PRes *s = stream_arg(&args[0], "fgets");
      int64_t lim = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? get_long(deref(&args[1])) - 1 : -1;
      Buf b = {0};
      int c;
      while ((lim < 0 || b.n < lim) && (c = fgetc(s->fp)) != EOF) {
        char ch = (char)c;
        buf_put(&b, &ch, 1);
        if (ch == '\n') break;
      }
      if (!b.n) {
        free(b.p);
        set_bool(r, 0);
      } else {
        set_pstr(r, buf_str(&b));
      }
      return 1;
    }
    case B_FGETC: {
      PRes *s = stream_arg(&args[0], "fgetc");
      int c = fgetc(s->fp);
      if (c == EOF) set_bool(r, 0);
      else {
        char ch = (char)c;
        set_pstr(r, new_str(&ch, 1));
      }
      return 1;
    }
    case B_FEOF: {
      PRes *s = stream_arg(&args[0], "feof");
      set_bool(r, s->eof || feof(s->fp) != 0); /* as php: true once a read met the end */
      return 1;
    }
    case B_FFLUSH: set_bool(r, fflush(stream_arg(&args[0], "fflush")->fp) == 0); return 1;
    case B_REWIND: rewind(stream_arg(&args[0], "rewind")->fp); set_bool(r, 1); return 1;
    case B_FTELL: set_long(r, ftell(stream_arg(&args[0], "ftell")->fp)); return 1;
    case B_FSEEK: {
      PRes *s = stream_arg(&args[0], "fseek");
      int whence = nargs > 2 ? (int)get_long(deref(&args[2])) : SEEK_SET;
      set_long(r, fseek(s->fp, get_long(deref(&args[1])), whence) == 0 ? 0 : -1);
      return 1;
    }
    case B_FTRUNCATE: {
      PRes *s = stream_arg(&args[0], "ftruncate");
      fflush(s->fp);
      set_bool(r, ftruncate(fileno(s->fp), (off_t)get_long(deref(&args[1]))) == 0);
      return 1;
    }
    case B_STREAM_GET_CONTENTS: {
      PRes *s = stream_arg(&args[0], "stream_get_contents");
      int64_t max = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? get_long(deref(&args[1])) : -1;
      int64_t off = nargs > 2 ? get_long(deref(&args[2])) : -1;
      if (off >= 0) fseek(s->fp, off, SEEK_SET);
      Buf b = {0};
      char t[8192];
      size_t n;
      while ((max < 0 || b.n < max) && (n = fread(t, 1, max < 0 || max - b.n > (int64_t)sizeof t ? sizeof t : (size_t)(max - b.n), s->fp)) > 0)
        buf_put(&b, t, (int64_t)n);
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_STREAM_ISATTY:
    case B_POSIX_ISATTY: {
      const PV *d = deref(&args[0]);
      int fd = d->tag == PHP_RESOURCE && res_of(d)->fp && !res_of(d)->closed ? fileno(res_of(d)->fp)
               : d->tag == PHP_LONG ? (int)d->v : -1;
      set_bool(r, fd >= 0 && isatty(fd));
      return 1;
    }
    case B_GET_RESOURCE_TYPE: {
      const PV *d = deref(&args[0]);
      if (d->tag != PHP_RESOURCE) fatalf("TypeError", "get_resource_type(): Argument #1 ($resource) must be of type resource, %s given", type_name(d));
      set_pstr(r, cstr(res_of(d)->type));
      return 1;
    }
    case B_GET_RESOURCE_ID: {
      const PV *d = deref(&args[0]);
      if (d->tag != PHP_RESOURCE) fatalf("TypeError", "get_resource_id(): Argument #1 ($resource) must be of type resource, %s given", type_name(d));
      set_long(r, res_of(d)->id);
      return 1;
    }
    case B_OPENDIR: {
      PStr *p = to_str(deref(&args[0]));
      DIR *d = opendir(phprt_fs(p->s));
      if (!d) {
        warnf("opendir(%s): Failed to open directory: %s", p->s, strerror(errno));
        set_bool(r, 0);
        return 1;
      }
      PRes *res = phprt_new_res(r, NULL, d);
      res->dir_kind = 1;
      cur_dir = res;
      return 1;
    }
    case B_READDIR: {
      PRes *d = dir_arg(args, nargs, "readdir");
      struct dirent *e = readdir((DIR *)d->dir);
      if (!e) set_bool(r, 0);
      else set_pstr(r, cstr(e->d_name));
      return 1;
    }
    case B_CLOSEDIR: {
      PRes *d = dir_arg(args, nargs, "closedir");
      closedir((DIR *)d->dir);
      d->closed = 1;
      d->type = "Unknown";
      if (cur_dir == d) cur_dir = NULL;
      set_null(r);
      return 1;
    }
    case B_REWINDDIR: rewinddir((DIR *)dir_arg(args, nargs, "rewinddir")->dir); set_null(r); return 1;
    /* ---- serialize */
    case B_SERIALIZE: {
      Buf b = {0};
      ser(&b, &args[0], 0);
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_UNSERIALIZE: {
      const PV *d = deref(&args[0]);
      if (d->tag != PHP_STRING) d = &(PV){0};
      PStr *s = to_str(deref(&args[0]));
      Unser u = {s->s, s->s, s->s + s->len, 0};
      PV out = {0};
      set_null(&out);
      if (s->len == 0 || !unser(&u, &out)) {
        if (s->len) noticef("unserialize(): Error at offset %lld of %lld bytes", (long long)(u.p - s->s), (long long)s->len);
        set_bool(r, 0);
        return 1;
      }
      *r = out;
      return 1;
    }
    /* ---- strings */
    case B_STRIP_TAGS: {
      PStr *s = to_str(deref(&args[0]));
      PStr *allow = NULL;
      if (nargs > 1) {
        const PV *a = deref(&args[1]);
        if (a->tag == PHP_ARRAY) {
          Buf ab = {0};
          for (int64_t e = 0; e < arr(a)->n; e++) {
            if (arr(a)->vals[e].tag == PHP_UNDEF) continue;
            buf_puts(&ab, "<");
            PStr *t = to_str(&arr(a)->vals[e]);
            buf_put(&ab, t->s, t->len);
            buf_puts(&ab, ">");
          }
          allow = buf_str(&ab);
        } else if (a->tag != PHP_NULL) {
          allow = to_str(a);
        }
      }
      Buf b = {0};
      for (int64_t i = 0; i < s->len;) {
        char c = s->s[i];
        if (c != '<') {
          buf_put(&b, &c, 1);
          i++;
          continue;
        }
        if (i + 1 < s->len && isspace((unsigned char)s->s[i + 1])) {
          buf_put(&b, &c, 1);
          i++;
          continue;
        }
        /* a comment: to its end */
        if (i + 3 < s->len && !strncmp(s->s + i, "<!--", 4)) {
          const char *e = NULL;
          for (int64_t j = i + 4; j + 2 < s->len; j++)
            if (!strncmp(s->s + j, "-->", 3)) { e = s->s + j + 3; break; }
          i = e ? e - s->s : s->len;
          continue;
        }
        int64_t j = i + 1;
        char q = 0;
        int depth = 1;
        for (; j < s->len; j++) {
          char d = s->s[j];
          if (q) {
            if (d == q) q = 0;
          } else if (d == '"' || d == '\'') {
            q = d;
          } else if (d == '<') {
            depth++;
          } else if (d == '>') {
            if (--depth == 0) break;
          }
        }
        int64_t end = j < s->len ? j + 1 : s->len;
        if (allow && j < s->len) {
          /* the tag's name, lowercased, as <name> */
          int64_t k = i + 1;
          if (k < end && s->s[k] == '/') k++;
          Buf nb = {0};
          buf_puts(&nb, "<");
          while (k < end && (isalnum((unsigned char)s->s[k]) || s->s[k] == '-')) {
            char lc = (char)tolower((unsigned char)s->s[k++]);
            buf_put(&nb, &lc, 1);
          }
          buf_puts(&nb, ">");
          PStr *tn = buf_str(&nb);
          int ok = tn->len > 2;
          if (ok) {
            ok = 0;
            for (int64_t a = 0; a + tn->len <= allow->len; a++)
              if (!strncasecmp(allow->s + a, tn->s, (size_t)tn->len)) { ok = 1; break; }
          }
          if (ok) buf_put(&b, s->s + i, end - i);
        }
        i = end;
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_HTML_ENTITY_DECODE:
    case B_HTMLSPECIALCHARS_DECODE: {
      int64_t flags = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? get_long(deref(&args[1])) : 3 | 8;
      set_pstr(r, decode_entities(to_str(deref(&args[0])), flags, id == B_HTML_ENTITY_DECODE));
      return 1;
    }
    case B_HTMLENTITIES: {
      PStr *s = to_str(deref(&args[0]));
      int64_t flags = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? get_long(deref(&args[1])) : 3 | 8;
      int dbl = nargs > 3 ? phprt_truthy(&args[3]) : 1;
      Buf b = {0};
      for (int64_t i = 0; i < s->len;) {
        unsigned char c = (unsigned char)s->s[i];
        if (c == '&') {
          if (!dbl) {
            int64_t j = i + 1;
            while (j < s->len && j - i < 12 && (isalnum((unsigned char)s->s[j]) || s->s[j] == '#')) j++;
            if (j < s->len && s->s[j] == ';' && j > i + 1) {
              buf_put(&b, s->s + i, j - i + 1);
              i = j + 1;
              continue;
            }
          }
          buf_puts(&b, "&amp;");
          i++;
        } else if (c == '<') { buf_puts(&b, "&lt;"); i++; }
        else if (c == '>') { buf_puts(&b, "&gt;"); i++; }
        else if (c == '"' && (flags & 2)) { buf_puts(&b, "&quot;"); i++; }
        else if (c == '\'' && (flags & 1)) { buf_puts(&b, (flags & 48) ? "&apos;" : "&#039;"); i++; }
        else if (c >= 0x80) {
          int n;
          long cp = get_utf8((const unsigned char *)s->s + i, s->len - i, &n);
          if (cp < 0) {
            if (flags & 8) buf_puts(&b, "\xEF\xBF\xBD");
            else if (!(flags & 4)) {
              free(b.p);
              set_pstr(r, cstr(""));
              return 1;
            }
            i++;
            continue;
          }
          const char *name = NULL;
          for (size_t k = 0; k < sizeof entities / sizeof entities[0]; k++)
            if (entities[k].cp == (unsigned)cp) { name = entities[k].name; break; }
          if (name) {
            buf_puts(&b, "&");
            buf_puts(&b, name);
            buf_puts(&b, ";");
          } else {
            buf_put(&b, s->s + i, n);
          }
          i += n;
        } else {
          buf_put(&b, (char *)&c, 1);
          i++;
        }
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_STRIPSLASHES: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == '\\') {
          if (++i >= s->len) break;
          c = s->s[i] == '0' ? 0 : s->s[i];
        }
        buf_put(&b, &c, 1);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_ADDSLASHES: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == 0) buf_puts(&b, "\\0");
        else {
          if (c == '\'' || c == '"' || c == '\\') buf_puts(&b, "\\");
          buf_put(&b, &c, 1);
        }
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_ADDCSLASHES: {
      PStr *s = to_str(deref(&args[0])), *list = to_str(deref(&args[1]));
      unsigned char mask[256] = {0};
      for (int64_t i = 0; i < list->len; i++) {
        unsigned char c = (unsigned char)list->s[i];
        if (i + 3 < list->len && list->s[i + 1] == '.' && list->s[i + 2] == '.' && (unsigned char)list->s[i + 3] >= c) {
          for (unsigned x = c; x <= (unsigned char)list->s[i + 3]; x++) mask[x] = 1;
          i += 3;
        } else {
          mask[c] = 1;
        }
      }
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->s[i];
        if (!mask[c]) {
          buf_put(&b, (char *)&c, 1);
          continue;
        }
        char t[8];
        if (c < 32 || c > 126) {
          const char *esc = c == '\n' ? "n" : c == '\t' ? "t" : c == '\r' ? "r" : c == '\a' ? "a" : c == '\v' ? "v" : c == '\b' ? "b" : c == '\f' ? "f" : NULL;
          if (esc) snprintf(t, sizeof t, "\\%s", esc);
          else snprintf(t, sizeof t, "\\%03o", c);
        } else {
          snprintf(t, sizeof t, "\\%c", c);
        }
        buf_puts(&b, t);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_STRIPCSLASHES: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c != '\\' || i + 1 >= s->len) {
          buf_put(&b, &c, 1);
          continue;
        }
        c = s->s[++i];
        switch (c) {
          case 'n': c = '\n'; break;
          case 't': c = '\t'; break;
          case 'r': c = '\r'; break;
          case 'a': c = '\a'; break;
          case 'v': c = '\v'; break;
          case 'b': c = '\b'; break;
          case 'f': c = '\f'; break;
          case 'x':
            if (i + 1 < s->len && isxdigit((unsigned char)s->s[i + 1])) {
              int v = 0, k = 0;
              while (k < 2 && i + 1 < s->len && isxdigit((unsigned char)s->s[i + 1])) {
                char h = s->s[++i];
                v = v * 16 + (isdigit((unsigned char)h) ? h - '0' : tolower((unsigned char)h) - 'a' + 10);
                k++;
              }
              c = (char)v;
            }
            break;
          default:
            if (c >= '0' && c <= '7') {
              int v = c - '0', k = 1;
              while (k < 3 && i + 1 < s->len && s->s[i + 1] >= '0' && s->s[i + 1] <= '7') {
                v = v * 8 + (s->s[++i] - '0');
                k++;
              }
              c = (char)v;
            }
        }
        buf_put(&b, &c, 1);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_STRTOK: {
      static PStr *tok_s;
      static int64_t tok_pos;
      PStr *delim;
      if (nargs > 1) {
        tok_s = to_str(deref(&args[0]));
        tok_pos = 0;
        delim = to_str(deref(&args[1]));
      } else {
        delim = to_str(deref(&args[0]));
      }
      if (!tok_s) {
        set_bool(r, 0);
        return 1;
      }
      while (tok_pos < tok_s->len && memchr(delim->s, tok_s->s[tok_pos], (size_t)delim->len)) tok_pos++;
      if (tok_pos >= tok_s->len) {
        set_bool(r, 0);
        return 1;
      }
      int64_t st = tok_pos;
      while (tok_pos < tok_s->len && !memchr(delim->s, tok_s->s[tok_pos], (size_t)delim->len)) tok_pos++;
      set_pstr(r, new_str(tok_s->s + st, tok_pos - st));
      if (tok_pos < tok_s->len) tok_pos++;
      return 1;
    }
    case B_SIZEOF:
    case B_JOIN: {
      PV fn = {0};
      set_pstr(&fn, cstr(id == B_SIZEOF ? "count" : "implode"));
      PCall c;
      phprt_resolve_callable(&c, &fn);
      phprt_call(&c, r, args, nargs);
      return 1;
    }
    case B_LOG: {
      double x = get_double(deref(&args[0]));
      if (nargs > 1) {
        double base = get_double(deref(&args[1]));
        if (base <= 0) fatalf("ValueError", "log(): Argument #2 ($base) must be greater than 0");
        if (base == 1) fatalf("ValueError", "log(): Argument #2 ($base) must not be equal to 1");
        set_double(r, base == 2 ? log2(x) : base == 10 ? log10(x) : log(x) / log(base));
      } else {
        set_double(r, log(x));
      }
      return 1;
    }
    case B_LOG10: set_double(r, log10(get_double(deref(&args[0])))); return 1;
    case B_EXP: set_double(r, exp(get_double(deref(&args[0])))); return 1;
    case B_NATSORT:
    case B_NATCASESORT: {
      PArr *a = ref_array(&args[0], id == B_NATSORT ? "natsort" : "natcasesort");
      int64_t n = 0;
      int64_t *ix = xalloc(sizeof(int64_t) * (size_t)(a->n + 1));
      for (int64_t e = 0; e < a->n; e++)
        if (a->vals[e].tag != PHP_UNDEF) ix[n++] = e;
      /* a stable insertion sort (php's sort is stable) */
      for (int64_t i = 1; i < n; i++) {
        int64_t v = ix[i], j = i;
        while (j > 0 && natcmp(to_str(deref(&a->vals[ix[j - 1]])), to_str(deref(&a->vals[v])), id == B_NATCASESORT) > 0) {
          ix[j] = ix[j - 1];
          j--;
        }
        ix[j] = v;
      }
      PArr *o = new_arr(n + 1);
      for (int64_t i = 0; i < n; i++) *arr_lookup_w(o, &a->keys[ix[i]]) = a->vals[ix[i]];
      free(ix);
      set_parr(ref_target(&args[0], "natsort"), o);
      set_bool(r, 1);
      return 1;
    }
    case B_MB_STRLEN: {
      PStr *s = to_str(deref(&args[0]));
      set_long(r, mb_bytewise(args, nargs, 1) ? s->len : utf8_len(s));
      return 1;
    }
    case B_MB_STRTOLOWER: set_pstr(r, mb_case(to_str(deref(&args[0])), 0)); return 1;
    case B_MB_STRTOUPPER: set_pstr(r, mb_case(to_str(deref(&args[0])), 1)); return 1;
    case B_MB_SUBSTR: {
      PStr *s = to_str(deref(&args[0]));
      int bytes = mb_bytewise(args, nargs, 3);
      int64_t n = bytes ? s->len : utf8_len(s), st = get_long(deref(&args[1]));
      if (st < 0) st = n + st < 0 ? 0 : n + st;
      if (st > n) st = n;
      int64_t len = nargs > 2 && deref(&args[2])->tag != PHP_NULL ? get_long(deref(&args[2])) : n - st;
      if (len < 0) len = n - st + len < 0 ? 0 : n - st + len;
      if (st + len > n) len = n - st;
      int64_t b0 = bytes ? st : utf8_offset(s, st), b1 = bytes ? st + len : utf8_offset(s, st + len);
      set_pstr(r, new_str(s->s + b0, b1 - b0));
      return 1;
    }
    case B_MB_CHECK_ENCODING: {
      if (nargs == 0) {
        set_bool(r, 1);
        return 1;
      }
      const PV *v = deref(&args[0]);
      set_bool(r, v->tag == PHP_STRING ? valid_utf8(str(v)) : 1);
      return 1;
    }
    case B_MB_CHR: {
      int64_t cp = get_long(deref(&args[0]));
      if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) {
        set_bool(r, 0);
        return 1;
      }
      char o[4];
      set_pstr(r, new_str(o, put_utf8(o, (unsigned)cp)));
      return 1;
    }
    case B_MB_ORD: {
      PStr *s = to_str(deref(&args[0]));
      if (!s->len) fatalf("ValueError", "mb_ord(): Argument #1 ($string) must not be empty");
      int n;
      long cp = get_utf8((const unsigned char *)s->s, s->len, &n);
      if (cp < 0) set_bool(r, 0);
      else set_long(r, cp);
      return 1;
    }
    case B_MB_STRPOS: {
      PStr *h = to_str(deref(&args[0])), *nd = to_str(deref(&args[1]));
      int64_t off = nargs > 2 ? get_long(deref(&args[2])) : 0, hl = utf8_len(h);
      if (off < 0) off += hl;
      if (off < 0 || off > hl) fatalf("ValueError", "mb_strpos(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
      int64_t from = utf8_offset(h, off);
      for (int64_t i = from; i + nd->len <= h->len; i++)
        if (!memcmp(h->s + i, nd->s, (size_t)nd->len)) {
          set_long(r, utf8_len(new_str(h->s, i)));
          return 1;
        }
      set_bool(r, 0);
      return 1;
    }
    case B_MB_STR_SPLIT: {
      PStr *s = to_str(deref(&args[0]));
      int64_t len = nargs > 1 ? get_long(deref(&args[1])) : 1;
      if (len < 1) fatalf("ValueError", "mb_str_split(): Argument #2 ($length) must be greater than 0");
      PArr *a = new_arr(8);
      for (int64_t i = 0; i < s->len;) {
        int64_t j = i, k = 0;
        while (j < s->len && k < len) {
          j++;
          while (j < s->len && ((unsigned char)s->s[j] & 0xC0) == 0x80) j++;
          k++;
        }
        set_pstr(arr_append(a), new_str(s->s + i, j - i));
        i = j;
      }
      set_parr(r, a);
      return 1;
    }
    case B_CTYPE_PRINT:
    case B_CTYPE_GRAPH:
    case B_CTYPE_CNTRL: {
      const PV *v = deref(&args[0]);
      if (v->tag != PHP_STRING) {
        set_bool(r, 0);
        return 1;
      }
      PStr *s = str(v);
      int ok = s->len > 0;
      for (int64_t i = 0; ok && i < s->len; i++) {
        int c = (unsigned char)s->s[i];
        ok = id == B_CTYPE_PRINT ? (c >= 32 && c < 127) : id == B_CTYPE_GRAPH ? (c > 32 && c < 127) : (c < 32 || c == 127);
      }
      set_bool(r, ok);
      return 1;
    }
    case B_PARSE_STR: {
      PStr *s = to_str(deref(&args[0]));
      PArr *out = new_arr(8);
      const char *p = s->s, *end = s->s + s->len;
      while (p < end) {
        const char *amp = memchr(p, '&', (size_t)(end - p));
        const char *pe = amp ? amp : end;
        const char *eq = memchr(p, '=', (size_t)(pe - p));
        if (pe > p) {
          PStr *k = url_decode(new_str(p, (eq ? eq : pe) - p), 0);
          PV v = {0};
          set_pstr(&v, eq ? url_decode(new_str(eq + 1, pe - eq - 1), 0) : cstr(""));
          parse_str_pair(out, k, &v);
        }
        p = amp ? amp + 1 : end;
      }
      PV res = {0};
      set_parr(&res, out);
      phprt_assign(&args[1], &res);
      set_null(r);
      return 1;
    }
    case B_ERROR_LOG: {
      PStr *m = to_str(deref(&args[0]));
      int64_t type = nargs > 1 ? get_long(deref(&args[1])) : 0;
      if (type == 3 && nargs > 2) {
        FILE *f = fopen(phprt_fs(to_str(deref(&args[2]))->s), "ab");
        if (!f) {
          set_bool(r, 0);
          return 1;
        }
        fwrite(m->s, 1, (size_t)m->len, f);
        fclose(f);
      } else {
        fflush(stdout);
        fwrite(m->s, 1, (size_t)m->len, stderr);
        fputc('\n', stderr);
      }
      set_bool(r, 1);
      return 1;
    }
    case B_ASSERT: {
      if (!phprt_truthy(&args[0])) {
        const PV *d = nargs > 1 ? deref(&args[1]) : NULL;
        if (d && d->tag == PHP_OBJECT) phprt_throw(d);
        phprt_throw_new("AssertionError", d && d->tag != PHP_NULL ? to_str(d)->s : "assert(false)");
      }
      set_bool(r, 1);
      return 1;
    }
    case B_GLOB: {
      PStr *pat = to_str(deref(&args[0]));
      int flags = nargs > 1 ? (int)get_long(deref(&args[1])) : 0;
      glob_t g;
      memset(&g, 0, sizeof g);
      PArr *a = new_arr(8);
      int rc = glob(phprt_fs(pat->s), flags & (GLOB_ERR | GLOB_MARK | GLOB_NOSORT | GLOB_NOCHECK | GLOB_NOESCAPE | GLOB_BRACE | GLOB_ONLYDIR), NULL, &g);
      if (rc == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
          if ((flags & GLOB_ONLYDIR)) {
            struct stat st;
            if (stat(g.gl_pathv[i], &st) != 0 || !S_ISDIR(st.st_mode)) continue;
          }
          char back[PATH_MAX * 2];
          snprintf(back, sizeof back, "%s", g.gl_pathv[i]);
          phprt_fs_back(back, sizeof back);
          set_pstr(arr_append(a), cstr(back));
        }
      }
      globfree(&g);
      set_parr(r, a);
      return 1;
    }
    case B_RANDOM_BYTES: {
      int64_t n = get_long(deref(&args[0]));
      if (n < 1) fatalf("ValueError", "random_bytes(): Argument #1 ($length) must be greater than 0");
      char *b = xalloc((size_t)n);
      for (int64_t got = 0; got < n;) {
        ssize_t k = getrandom(b + got, (size_t)(n - got), 0);
        if (k <= 0) break;
        got += k;
      }
      set_pstr(r, new_str(b, n));
      free(b);
      return 1;
    }
    case B_HASH_HMAC: {
      PStr *algo = to_str(deref(&args[0]));
      if (strcasecmp(algo->s, "md5") && strcasecmp(algo->s, "sha1") && strcasecmp(algo->s, "sha256")) {
        const EVP_MD *md = php_md(algo->s);
        if (!md) fatalf("ValueError", "hash_hmac(): Argument #1 ($algo) must be a valid cryptographic hashing algorithm");
        PStr *key = to_str(deref(&args[2])), *data = to_str(deref(&args[1]));
        unsigned char out[EVP_MAX_MD_SIZE];
        unsigned int ol = 0;
        HMAC(md, key->s, (int)key->len, (const unsigned char *)data->s, (size_t)data->len, out, &ol);
        digest_result(r, out, (int)ol, nargs > 3 && phprt_truthy(&args[3]));
        return 1;
      }
      unsigned char d[32];
      int n;
      hmac(algo->s, to_str(deref(&args[2])), to_str(deref(&args[1])), d, &n);
      digest_result(r, d, n, nargs > 3 && phprt_truthy(&args[3]));
      return 1;
    }
    case B_MD5_FILE:
    case B_SHA1_FILE: {
      int ok;
      PStr *p = to_str(deref(&args[0])), *c = read_file_all(p->s, &ok);
      if (!ok) {
        warnf("%s(%s): Failed to open stream: No such file or directory", id == B_MD5_FILE ? "md5_file" : "sha1_file", p->s);
        set_bool(r, 0);
        return 1;
      }
      unsigned char d[20];
      if (id == B_MD5_FILE) md5((const unsigned char *)c->s, (size_t)c->len, d);
      else sha1((const unsigned char *)c->s, (size_t)c->len, d);
      digest_result(r, d, id == B_MD5_FILE ? 16 : 20, nargs > 1 && phprt_truthy(&args[1]));
      return 1;
    }
    case B_FILEMTIME:
    case B_FILESIZE:
    case B_FILEPERMS: {
      PStr *p = to_str(deref(&args[0]));
      struct stat st;
      if (stat(phprt_fs(p->s), &st) != 0) {
        warnf("%s(): stat failed for %s", id == B_FILEMTIME ? "filemtime" : id == B_FILESIZE ? "filesize" : "fileperms", p->s);
        set_bool(r, 0);
        return 1;
      }
      set_long(r, id == B_FILEMTIME ? (int64_t)st.st_mtime : id == B_FILESIZE ? (int64_t)st.st_size : (int64_t)st.st_mode);
      return 1;
    }
    case B_TOUCH: {
      PStr *p = to_str(deref(&args[0]));
      FILE *f = fopen(phprt_fs(p->s), "ab");
      if (!f) {
        warnf("touch(): Unable to create file %s because %s", p->s, strerror(errno));
        set_bool(r, 0);
        return 1;
      }
      fclose(f);
      if (nargs > 1 && deref(&args[1])->tag != PHP_NULL) {
        struct utimbuf u;
        u.modtime = (time_t)get_long(deref(&args[1]));
        u.actime = nargs > 2 && deref(&args[2])->tag != PHP_NULL ? (time_t)get_long(deref(&args[2])) : u.modtime;
        utime(phprt_fs(p->s), &u);
      } else {
        utime(phprt_fs(p->s), NULL);
      }
      set_bool(r, 1);
      return 1;
    }
    case B_TEMPNAM: {
      PStr *dir = to_str(deref(&args[0])), *pre = to_str(deref(&args[1]));
      struct stat st;
      const char *d = dir->len && stat(phprt_fs(dir->s), &st) == 0 && S_ISDIR(st.st_mode) ? phprt_fs(dir->s) : "/tmp";
      char path[4096];
      snprintf(path, sizeof path, "%s/%.63sXXXXXX", d, pre->s);
      int fd = mkstemp(path);
      if (fd < 0) {
        set_bool(r, 0);
        return 1;
      }
      close(fd);
      phprt_fs_back(path, sizeof path);
      set_pstr(r, cstr(path));
      return 1;
    }
    case B_IS_EXECUTABLE: {
      PStr *p = to_str(deref(&args[0]));
      struct stat st;
      set_bool(r, stat(phprt_fs(p->s), &st) == 0 && S_ISREG(st.st_mode) && access(phprt_fs(p->s), X_OK) == 0);
      return 1;
    }
    case B_IS_LINK: {
      PStr *p = to_str(deref(&args[0]));
      struct stat st;
      set_bool(r, lstat(phprt_fs(p->s), &st) == 0 && S_ISLNK(st.st_mode));
      return 1;
    }
    case B_COPY: {
      int ok;
      PStr *from = to_str(deref(&args[0])), *to = to_str(deref(&args[1])), *c = read_file_all(from->s, &ok);
      if (!ok) {
        warnf("copy(%s): Failed to open stream: No such file or directory", from->s);
        set_bool(r, 0);
        return 1;
      }
      FILE *f = fopen(phprt_fs(to->s), "wb");
      if (!f) {
        warnf("copy(%s): Failed to open stream: %s", to->s, strerror(errno));
        set_bool(r, 0);
        return 1;
      }
      fwrite(c->s, 1, (size_t)c->len, f);
      fclose(f);
      set_bool(r, 1);
      return 1;
    }
    case B_RENAME: {
      PStr *from = to_str(deref(&args[0])), *to = to_str(deref(&args[1]));
      if (rename(phprt_fs(from->s), phprt_fs(to->s)) != 0) {
        warnf("rename(%s,%s): %s", from->s, to->s, strerror(errno));
        set_bool(r, 0);
      } else {
        set_bool(r, 1);
      }
      return 1;
    }
    case B_CHMOD: {
      PStr *p = to_str(deref(&args[0]));
      if (chmod(phprt_fs(p->s), (mode_t)get_long(deref(&args[1]))) != 0) {
        warnf("chmod(): %s", strerror(errno));
        set_bool(r, 0);
      } else {
        set_bool(r, 1);
      }
      return 1;
    }
    /* ---- dates */
    case B_DATE:
    case B_GMDATE: {
      int64_t ts = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? get_long(deref(&args[1])) : (int64_t)time(NULL);
      set_pstr(r, format_date(to_str(deref(&args[0])), ts, id == B_GMDATE));
      return 1;
    }
    case B_MKTIME:
    case B_GMMKTIME: {
      int gmt = id == B_GMMKTIME;
      struct tm tm;
      break_time((int64_t)time(NULL), gmt, &tm);
      int *fields[] = {&tm.tm_hour, &tm.tm_min, &tm.tm_sec, &tm.tm_mon, &tm.tm_mday, &tm.tm_year};
      for (int i = 0; i < nargs && i < 6; i++) {
        const PV *v = deref(&args[i]);
        if (v->tag == PHP_NULL) continue;
        int64_t x = get_long(v);
        if (i == 3) x -= 1;
        if (i == 5) {
          if (x >= 0 && x < 70) x += 2000;
          else if (x >= 70 && x <= 100) x += 1900;
          x -= 1900;
        }
        *fields[i] = (int)x;
      }
      set_long(r, make_time(&tm, gmt));
      return 1;
    }
    case B_CHECKDATE: {
      int64_t m = get_long(deref(&args[0])), d = get_long(deref(&args[1])), y = get_long(deref(&args[2]));
      static const int ml[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
      int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
      set_bool(r, y >= 1 && y <= 32767 && m >= 1 && m <= 12 && d >= 1 && d <= ml[m - 1] + (m == 2 && leap));
      return 1;
    }
    case B_STRTOTIME: {
      int64_t base = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? get_long(deref(&args[1])) : (int64_t)time(NULL);
      int64_t t;
      if (parse_time(to_str(deref(&args[0]))->s, base, &t)) set_long(r, t);
      else set_bool(r, 0);
      return 1;
    }
    /* ---- network, filters */
    case B_GETHOSTBYNAME: {
      PStr *host = to_str(deref(&args[0]));
      if (memchr(host->s, '\0', host->len))
        fatalf("ValueError", "gethostbyname(): Argument #1 ($hostname) must not contain any null bytes");
      if (host->len > 255) {
        warnf("gethostbyname(): Host name cannot be longer than 255 characters");
        set_pstr(r, host);
        return 1;
      }
      const struct hostent *entry = gethostbyname(host->s);
      if (!entry || !entry->h_addr_list[0]) {
        set_pstr(r, host);
        return 1;
      }
      struct in_addr address;
      memcpy(&address, entry->h_addr_list[0], sizeof address);
      char ip[INET_ADDRSTRLEN];
      const char *result = inet_ntop(AF_INET, &address, ip, sizeof ip);
      set_pstr(r, result ? cstr(result) : host);
      return 1;
    }
    case B_IP2LONG: {
      struct in_addr a;
      PStr *s = to_str(deref(&args[0]));
      if (inet_pton(AF_INET, s->s, &a) != 1) set_bool(r, 0);
      else set_long(r, ntohl(a.s_addr));
      return 1;
    }
    case B_LONG2IP: {
      struct in_addr a;
      a.s_addr = htonl((uint32_t)get_long(deref(&args[0])));
      char t[INET_ADDRSTRLEN];
      inet_ntop(AF_INET, &a, t, sizeof t);
      set_pstr(r, cstr(t));
      return 1;
    }
    case B_FILTER_VAR: {
      const PV *v = deref(&args[0]);
      int64_t filter = nargs > 1 ? get_long(deref(&args[1])) : 516;
      PV *opts;
      int flags = filter_flags(args, nargs, &opts);
      int null_on_fail = (flags & 134217728) != 0;
      const PV *dflt = filter_opt(opts, "default");
      if (v->tag == PHP_ARRAY || v->tag == PHP_OBJECT) {
        if (dflt) *r = pv_copy(dflt);
        else if (null_on_fail) set_null(r);
        else set_bool(r, 0);
        return 1;
      }
      PStr *s = to_str(v);
      /* trimmed, as php's validating filters do */
      int64_t a = 0, z = s->len;
      while (a < z && isspace((unsigned char)s->s[a])) a++;
      while (z > a && isspace((unsigned char)s->s[z - 1])) z--;
      PStr *t = new_str(s->s + a, z - a);
      int ok = 0;
      PV out = {0};
      switch (filter) {
        case 257: { /* FILTER_VALIDATE_INT */
          const char *p = t->s;
          int neg = 0;
          if (*p == '-' || *p == '+') neg = *p++ == '-';
          int64_t val = 0;
          ok = *p != 0 && (*p != '0' || p[1] == 0);
          for (const char *q = p; ok && *q; q++) {
            if (!isdigit((unsigned char)*q)) ok = 0;
            else val = val * 10 + (*q - '0');
          }
          if (ok) {
            if (neg) val = -val;
            const PV *mn = filter_opt(opts, "min_range"), *mx = filter_opt(opts, "max_range");
            if ((mn && val < get_long(mn)) || (mx && val > get_long(mx))) ok = 0;
            set_long(&out, val);
          }
          break;
        }
        case 258: { /* FILTER_VALIDATE_BOOL */
          const char *p = t->s;
          if (!strcasecmp(p, "1") || !strcasecmp(p, "true") || !strcasecmp(p, "on") || !strcasecmp(p, "yes")) {
            ok = 1;
            set_bool(&out, 1);
          } else if (!*p || !strcasecmp(p, "0") || !strcasecmp(p, "false") || !strcasecmp(p, "off") || !strcasecmp(p, "no")) {
            ok = 1;
            set_bool(&out, 0);
          }
          if (!ok) {
            set_null(r);
            if (!null_on_fail) set_bool(r, 0);
            return 1;
          }
          if (v->tag == PHP_FALSE) set_bool(&out, 0);
          break;
        }
        case 259: { /* FILTER_VALIDATE_FLOAT */
          char *end;
          double d = strtod(t->s, &end);
          ok = t->len && !*end;
          set_double(&out, d);
          break;
        }
        case 274: { /* FILTER_VALIDATE_EMAIL */
          const char *at = strchr(t->s, '@');
          ok = at && at > t->s && strchr(at + 1, '.') && !strchr(at + 1, '@') && at[1] != '.' && t->s[t->len - 1] != '.' && !strchr(t->s, ' ');
          set_pstr(&out, t);
          break;
        }
        case 273: { /* FILTER_VALIDATE_URL */
          const char *c = strstr(t->s, "://");
          ok = c && c > t->s && c[3] && !strchr(t->s, ' ');
          for (const char *q = t->s; ok && q < c; q++)
            if (!isalnum((unsigned char)*q) && *q != '+' && *q != '-' && *q != '.') ok = 0;
          set_pstr(&out, t);
          break;
        }
        case 275: /* FILTER_VALIDATE_IP */
          ok = filter_valid_ip(s, flags);
          set_pstr(&out, s);
          break;
        case 277: /* FILTER_VALIDATE_DOMAIN */
          ok = filter_valid_domain(s, flags & (1 << 20)); /* FILTER_FLAG_HOSTNAME */
          set_pstr(&out, s);
          break;
        default: /* FILTER_DEFAULT and the rest: the string */
          ok = 1;
          set_pstr(&out, s);
      }
      if (ok) *r = out;
      else if (dflt) *r = pv_copy(dflt);
      else if (null_on_fail) set_null(r);
      else set_bool(r, 0);
      return 1;
    }
    case B_IGNORE_USER_ABORT: set_long(r, 0); return 1;
    case B_SESSION_STATUS:
    case B_SESSION_START:
    case B_SESSION_ID:
    case B_SESSION_NAME:
    case B_SESSION_WRITE_CLOSE:
    case B_SESSION_COMMIT:
    case B_SESSION_ABORT:
    case B_SESSION_RESET:
    case B_SESSION_UNSET:
    case B_SESSION_DESTROY:
    case B_SESSION_REGENERATE_ID:
    case B_SESSION_CREATE_ID:
    case B_SESSION_ENCODE:
    case B_SESSION_DECODE:
    case B_SESSION_GET_COOKIE_PARAMS:
    case B_SESSION_SET_COOKIE_PARAMS:
    case B_SESSION_SAVE_PATH:
    case B_SESSION_CACHE_LIMITER:
    case B_SESSION_CACHE_EXPIRE:
    case B_SESSION_MODULE_NAME:
    case B_SESSION_GC: return session_builtin(id, r, args, nargs);
    default: return 0;  /* the next dispatcher of builtin_chain (phprt.c) */
  }
}
