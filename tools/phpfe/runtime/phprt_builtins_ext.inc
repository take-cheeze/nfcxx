/* More of PHP's library, for whole programs (Laravel, WordPress): errors (error_get_last), processes (exec, popen),
 * file metadata (stat), streams' metadata and contexts, pack/unpack, iconv and the UTF-8 mb_* functions php's
 * mbstring has, CSV, the declared classes and functions, and smaller string and math functions. Included at the end of
 * phprt.c; web_builtin's default comes here. */

#include <fnmatch.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netdb.h>
#include <poll.h>
#include <grp.h>
#include <pwd.h>

PArr *phprt_all_functions(void);
PArr *phprt_all_constants(void);

/* ---- the last error (error_get_last): set by phprt_user_error when php's own handling reports it */
static int last_err_type;
static PStr *last_err_msg;
static const char *last_err_file;
static int last_err_line;

void phprt_note_error(int level, const char *msg) {
  last_err_type = level;
  last_err_msg = cstr(msg);
  last_err_file = phprt_file;
  last_err_line = phprt_line;
}

static void stat_array(PV *r, const struct stat *st) {
  PArr *a = new_arr(26);
  int64_t v[13] = {(int64_t)st->st_dev, (int64_t)st->st_ino, (int64_t)st->st_mode, (int64_t)st->st_nlink,
                   (int64_t)st->st_uid, (int64_t)st->st_gid, (int64_t)st->st_rdev, (int64_t)st->st_size,
                   (int64_t)st->st_atime, (int64_t)st->st_mtime, (int64_t)st->st_ctime, (int64_t)st->st_blksize,
                   (int64_t)st->st_blocks};
  static const char *names[13] = {"dev", "ino", "mode", "nlink", "uid", "gid", "rdev", "size", "atime", "mtime",
                                  "ctime", "blksize", "blocks"};
  for (int i = 0; i < 13; i++) set_long(arr_append(a), v[i]);
  for (int i = 0; i < 13; i++) set_long(arr_set_cstr(a, names[i]), v[i]);
  set_parr(r, a);
}

/* the shell's output of CMD, or NULL when it cannot run; *STATUS its exit status */
static PStr *run_shell(const char *cmd, int *status, int echo) {
  fflush(stdout);
  FILE *f = popen(cmd, "r");
  if (!f) return NULL;
  Buf b = {0};
  char chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) {
    if (echo) phprt_out(chunk, (int64_t)n);
    buf_put(&b, chunk, (int64_t)n);
  }
  int st = pclose(f);
  *status = WIFEXITED(st) ? WEXITSTATUS(st) : 255;
  return buf_str(&b);
}

/* ---- pack / unpack */
static int64_t pack_count(const char *f, size_t *i, size_t n, int *star) {
  *star = 0;
  if (*i < n && f[*i] == '*') {
    (*i)++;
    *star = 1;
    return -1;
  }
  if (*i < n && isdigit((unsigned char)f[*i])) {
    int64_t c = 0;
    while (*i < n && isdigit((unsigned char)f[*i])) c = c * 10 + (f[(*i)++] - '0');
    return c;
  }
  return 1;
}

static void put_int(Buf *b, uint64_t v, int size, int big) {
  unsigned char t[8];
  for (int k = 0; k < size; k++) t[big ? size - 1 - k : k] = (unsigned char)(v >> (8 * k));
  buf_put(b, (const char *)t, size);
}

static int int_size(char c, int *big) {
  *big = 0;
  switch (c) {
    case 'c': case 'C': return 1;
    case 's': case 'S': case 'v': return 2;
    case 'n': *big = 1; return 2;
    case 'i': case 'I': case 'l': case 'L': case 'V': return 4;
    case 'N': *big = 1; return 4;
    case 'q': case 'Q': case 'P': return 8;
    case 'J': *big = 1; return 8;
    default: return 0;
  }
}

static void do_pack(PV *r, PV *args, int nargs) {
  PStr *fs = to_str(deref(&args[0]));
  const char *f = fs->s;
  size_t n = (size_t)fs->len, i = 0;
  int ai = 1;
  Buf b = {0};
  while (i < n) {
    char c = f[i++];
    int star;
    int64_t cnt = pack_count(f, &i, n, &star);
    int big;
    int size = int_size(c, &big);
    if (c == 'a' || c == 'A' || c == 'Z' || c == 'h' || c == 'H') {
      if (ai >= nargs) fatalf("ValueError", "Type %c: not enough arguments", c);
      PStr *s = to_str(deref(&args[ai++]));
      if (c == 'h' || c == 'H') {
        int64_t digits = star ? s->len : cnt;
        if (digits > s->len) digits = s->len;
        for (int64_t k = 0; k < digits; k += 2) {
          int hi = 0, lo = 0;
          for (int half = 0; half < 2; half++) {
            char ch = k + half < digits ? s->s[k + half] : '0';
            int v = isdigit((unsigned char)ch) ? ch - '0' : (tolower((unsigned char)ch) - 'a' + 10) & 15;
            if (half == 0) hi = v; else lo = v;
          }
          unsigned char byte = c == 'H' ? (unsigned char)(hi << 4 | lo) : (unsigned char)(lo << 4 | hi);
          buf_put(&b, (const char *)&byte, 1);
        }
        continue;
      }
      int64_t len = star ? s->len + (c == 'Z') : cnt;
      for (int64_t k = 0; k < len; k++) {
        char ch = k < s->len ? s->s[k] : (c == 'A' ? ' ' : '\0');
        if (c == 'Z' && k == len - 1) ch = '\0';
        buf_put(&b, &ch, 1);
      }
      continue;
    }
    if (c == 'x') {
      for (int64_t k = 0; k < (star ? 0 : cnt); k++) buf_put(&b, "", 1);
      continue;
    }
    if (c == 'X') {
      int64_t back = star ? 0 : cnt;
      b.n = back > b.n ? 0 : b.n - back;
      continue;
    }
    if (c == '@') {
      int64_t to = star ? b.n : cnt;
      while (b.n < to) buf_put(&b, "", 1);
      b.n = to;
      continue;
    }
    if (size || c == 'f' || c == 'g' || c == 'G' || c == 'd' || c == 'e' || c == 'E') {
      int64_t times = star ? nargs - ai : cnt;
      for (int64_t k = 0; k < times; k++) {
        if (ai >= nargs) fatalf("ValueError", "Type %c: too few arguments", c);
        const PV *v = deref(&args[ai++]);
        if (size) {
          put_int(&b, (uint64_t)get_long(v), size, big);
        } else if (c == 'f' || c == 'g' || c == 'G') {
          float x = (float)get_double(v);
          uint32_t u;
          memcpy(&u, &x, 4);
          put_int(&b, u, 4, c == 'G');
        } else {
          double x = get_double(v);
          uint64_t u;
          memcpy(&u, &x, 8);
          put_int(&b, u, 8, c == 'E');
        }
      }
      continue;
    }
    fatalf("ValueError", "pack(): Type %c: unknown format code", c);
  }
  if (ai < nargs) warnf("pack(): %d arguments unused", nargs - ai);
  set_pstr(r, buf_str(&b));
}

static void do_unpack(PV *r, PV *args, int nargs) {
  PStr *fs = to_str(deref(&args[0])), *data = to_str(deref(&args[1]));
  int64_t pos = nargs > 2 ? get_long(deref(&args[2])) : 0;
  const char *f = fs->s;
  size_t n = (size_t)fs->len, i = 0;
  PArr *a = new_arr(4);
  while (i < n) {
    char c = f[i++];
    int star;
    int64_t cnt = pack_count(f, &i, n, &star);
    /* the name, up to '/' */
    size_t ns = i;
    while (i < n && f[i] != '/') i++;
    char name[128];
    snprintf(name, sizeof name, "%.*s", (int)(i - ns), f + ns);
    if (i < n) i++;
    int big;
    int size = int_size(c, &big);
    if (c == 'a' || c == 'A' || c == 'Z' || c == 'h' || c == 'H') {
      int64_t len = star ? data->len - pos : cnt;
      if (c == 'h' || c == 'H') len = star ? (data->len - pos) * 2 : cnt;
      int64_t bytes = (c == 'h' || c == 'H') ? (len + 1) / 2 : len;
      if (pos + bytes > data->len) {
        warnf("unpack(): Type %c: not enough input, need %lld, have %lld", c, (long long)bytes, (long long)(data->len - pos));
        set_bool(r, 0);
        return;
      }
      Buf b = {0};
      if (c == 'h' || c == 'H') {
        static const char hx[] = "0123456789abcdef";
        for (int64_t k = 0; k < len; k++) {
          unsigned char byte = (unsigned char)data->s[pos + k / 2];
          int nib = (k % 2 == 0) == (c == 'H') ? byte >> 4 : byte & 15;
          buf_put(&b, &hx[nib], 1);
        }
      } else {
        int64_t l = len;
        const char *s = data->s + pos;
        if (c == 'Z') {
          int64_t z = 0;
          while (z < l && s[z]) z++;
          l = z;
        } else if (c == 'A') {
          while (l > 0 && (s[l - 1] == ' ' || s[l - 1] == '\0' || s[l - 1] == '\t' || s[l - 1] == '\r' || s[l - 1] == '\n')) l--;
        }
        buf_put(&b, s, l);
      }
      set_pstr(arr_set_cstr(a, name[0] ? name : "1"), buf_str(&b));
      pos += bytes;
      continue;
    }
    if (c == 'x') { pos += star ? 0 : cnt; continue; }
    if (c == 'X') { pos -= star ? 0 : cnt; if (pos < 0) pos = 0; continue; }
    if (c == '@') { pos = (nargs > 2 ? get_long(deref(&args[2])) : 0) + cnt; continue; }
    int fsize = size ? size : (c == 'f' || c == 'g' || c == 'G') ? 4 : (c == 'd' || c == 'e' || c == 'E') ? 8 : 0;
    if (!fsize) fatalf("ValueError", "unpack(): Type %c: unknown format code", c);
    int64_t times = star ? (data->len - pos) / fsize : cnt;
    for (int64_t k = 0; k < times; k++) {
      if (pos + fsize > data->len) {
        warnf("unpack(): Type %c: not enough input, need %d, have %lld", c, fsize, (long long)(data->len - pos));
        set_bool(r, 0);
        return;
      }
      const unsigned char *p = (const unsigned char *)data->s + pos;
      int fbig = size ? big : (c == 'G' || c == 'E');
      uint64_t u = 0;
      for (int q = 0; q < fsize; q++) u |= (uint64_t)p[fbig ? fsize - 1 - q : q] << (8 * q);
      PV v = {0};
      if (size) {
        int64_t x = (int64_t)u;
        if (c == 'c') x = (int8_t)u;
        else if (c == 's') x = (int16_t)u;
        else if (c == 'i' || c == 'l') x = (int32_t)u;
        set_long(&v, x);
      } else if (fsize == 4) {
        uint32_t w = (uint32_t)u;
        float x;
        memcpy(&x, &w, 4);
        set_double(&v, x);
      } else {
        double x;
        memcpy(&x, &u, 8);
        set_double(&v, x);
      }
      char key[160];
      if (times > 1 || star || cnt > 1) snprintf(key, sizeof key, "%s%lld", name, (long long)(k + 1));
      else snprintf(key, sizeof key, "%s", name[0] ? name : "1");
      PV kv = {0};
      set_pstr(&kv, cstr(key));
      PV nk = norm_key(&kv);
      *arr_lookup_w(a, &nk) = v;
      pos += fsize;
    }
  }
  set_parr(r, a);
}

/* ---- UTF-8 helpers for the mb_* functions */
/* the display width of code point CP (east asian wide and fullwidth forms count 2), as mb_strwidth */
static int cp_width(long cp) {
  if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
      (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
      (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1F64F) || (cp >= 0x1F900 && cp <= 0x1F9FF) ||
      (cp >= 0x20000 && cp <= 0x3FFFD))
    return 2;
  return 1;
}

/* the code points of S (an invalid byte is U+003F, as mbstring's) */
static long *utf8_points(PStr *s, int64_t *count) {
  long *cps = xalloc(sizeof(long) * (size_t)(s->len + 1));
  int64_t n = 0;
  for (int64_t i = 0; i < s->len;) {
    int k;
    long cp = get_utf8((const unsigned char *)s->s + i, s->len - i, &k);
    if (cp < 0) { cp = '?'; k = 1; }
    cps[n++] = cp;
    i += k;
  }
  *count = n;
  return cps;
}

static PStr *utf8_of_points(const long *cps, int64_t n) {
  Buf b = {0};
  char t[4];
  for (int64_t i = 0; i < n; i++) buf_put(&b, t, put_utf8(t, (unsigned)cps[i]));
  return buf_str(&b);
}

/* an encoding iconv and mb_convert_encoding know: 0 UTF-8, 1 ISO-8859-1, 2 ASCII, 3 Windows-1252, -1 none */
static int enc_of(const char *name, int *ignore, int *translit) {
  char n[64];
  size_t k = 0;
  *ignore = *translit = 0;
  for (const char *p = name; *p && k < sizeof n - 1; p++) {
    if (*p == '/') {
      if (strcasestr(p, "//IGNORE")) *ignore = 1;
      if (strcasestr(p, "//TRANSLIT")) *translit = 1;
      break;
    }
    if (*p != '-' && *p != '_') n[k++] = (char)toupper((unsigned char)*p);
  }
  n[k] = 0;
  if (!strcmp(n, "UTF8")) return 0;
  if (!strcmp(n, "ISO88591") || !strcmp(n, "LATIN1") || !strcmp(n, "L1")) return 1;
  if (!strcmp(n, "ASCII") || !strcmp(n, "USASCII") || !strcmp(n, "US")) return 2;
  if (!strcmp(n, "WINDOWS1252") || !strcmp(n, "CP1252")) return 3;
  return -1;
}

/* S from encoding FROM to TO; NULL when a character cannot be written (unless IGNORE or TRANSLIT, '?') */
static PStr *convert_enc(PStr *s, int from, int to, int ignore, int translit, int subst) {
  Buf b = {0};
  char t[4];
  for (int64_t i = 0; i < s->len;) {
    long cp;
    int k = 1;
    if (from == 0) {
      cp = get_utf8((const unsigned char *)s->s + i, s->len - i, &k);
      if (cp < 0) {
        if (!ignore && !subst) { free(b.p); return NULL; }
        k = 1;
        cp = subst ? '?' : -1;
      }
    } else {
      cp = (unsigned char)s->s[i];
      if (from == 2 && cp > 0x7F) cp = subst ? '?' : -1;
    }
    i += k;
    if (cp < 0) continue;
    if (to == 0) {
      buf_put(&b, t, put_utf8(t, (unsigned)cp));
    } else {
      long lim = to == 2 ? 0x7F : 0xFF;
      if (cp > lim) {
        if (translit || subst) buf_put(&b, "?", 1);
        else if (!ignore) { free(b.p); return NULL; }
        continue;
      }
      char ch = (char)cp;
      buf_put(&b, &ch, 1);
    }
  }
  return buf_str(&b);
}


static void csv_row(Buf *b, PArr *fields, char sep, char enc, const char *esc, const char *eol) {
  int first = 1;
  for (int64_t e = 0; e < fields->n; e++) {
    if (fields->vals[e].tag == PHP_UNDEF) continue;
    if (!first) buf_put(b, &sep, 1);
    first = 0;
    PStr *f = to_str(deref(&fields->vals[e]));
    int quote = 0;
    for (int64_t k = 0; k < f->len; k++) {
      char c = f->s[k];
      if (c == sep || c == enc || c == '\n' || c == '\r' || c == '\t' || c == ' ' || (*esc && c == *esc)) quote = 1;
    }
    if (!quote) { buf_put(b, f->s, f->len); continue; }
    buf_put(b, &enc, 1);
    int escaped = 0;
    for (int64_t k = 0; k < f->len; k++) {
      char c = f->s[k];
      if (*esc && c == *esc) escaped = 1;
      else if (!escaped && c == enc) buf_put(b, &enc, 1);
      else escaped = 0;
      buf_put(b, &c, 1);
    }
    buf_put(b, &enc, 1);
  }
  buf_puts(b, eol);
}

/* one CSV record of S from *POS (fgetcsv, str_getcsv) */
static PArr *csv_parse(const char *s, int64_t len, int64_t *pos, char sep, char enc, char esc) {
  PArr *a = new_arr(4);
  int64_t i = *pos;
  for (;;) {
    Buf f = {0};
    while (i < len && (s[i] == ' ' || s[i] == '\t') && s[i] != sep) i++;
    if (i < len && s[i] == enc) {
      i++;
      for (;;) {
        if (i >= len) break;
        char c = s[i];
        if (esc && c == esc && i + 1 < len && esc != enc) {
          buf_put(&f, &s[i], 2);
          i += 2;
          continue;
        }
        if (c == enc) {
          if (i + 1 < len && s[i + 1] == enc) {
            buf_put(&f, &enc, 1);
            i += 2;
            continue;
          }
          i++;
          break;
        }
        buf_put(&f, &c, 1);
        i++;
      }
      while (i < len && s[i] != sep && s[i] != '\n' && s[i] != '\r') buf_put(&f, &s[i++], 1);
    } else {
      while (i < len && s[i] != sep && s[i] != '\n' && s[i] != '\r') buf_put(&f, &s[i++], 1);
    }
    set_pstr(arr_append(a), buf_str(&f));
    if (i < len && s[i] == sep) {
      i++;
      continue;
    }
    if (i < len && s[i] == '\r') i++;
    if (i < len && s[i] == '\n') i++;
    break;
  }
  *pos = i;
  return a;
}

static char opt_char(PV *args, int nargs, int i, char dflt) {
  if (nargs <= i) return dflt;
  PStr *s = to_str(deref(&args[i]));
  return s->len ? s->s[0] : 0;
}

static void class_names(PV *r, int want) {
  PArr *all = phprt_all_classes(), *a = new_arr(64);
  for (int64_t e = 0; all && e < all->n; e++) {
    if (all->vals[e].tag != PHP_PTR) continue;
    PClass *c = ptr_of(&all->vals[e]);
    int kind = c->flags & PHPCLASS_INTERFACE ? 1 : c->flags & PHPCLASS_TRAIT ? 2 : 0;
    if (kind != want) continue;
    if (strstr(c->name->s, "__Phprt")) continue; /* the runtime's own helpers */
    set_pstr(arr_append(a), c->name);
  }
  set_parr(r, a);
}


/* ---- array_udiff and kin: VALS 0 not compared, 1 as strings, 2 by a callback; KEYS 0 not compared, 1 equal, 2 by a
 * callback. The callbacks are the last arguments (the value one first). */
static int set_cmp(PCall *c, const PV *a, const PV *b) {
  PV args2[2], ret;
  args2[0] = pv_copy(deref(a));
  args2[1] = pv_copy(deref(b));
  memset(&ret, 0, sizeof ret);
  phprt_call(c, &ret, args2, 2);
  return (int)get_long(deref(&ret));
}

static void array_setop(PV *r, PV *args, int nargs, const char *fn, int intersect, int vals, int keys) {
  int ncb = (vals == 2) + (keys == 2);
  int narr = nargs - ncb;
  if (narr < 1) fatalf("ArgumentCountError", "%s() expects at least %d arguments, %d given", fn, ncb + 1, nargs);
  PCall vc, kc;
  if (vals == 2) phprt_resolve_callable(&vc, &args[narr]);
  if (keys == 2) phprt_resolve_callable(&kc, &args[nargs - 1]);
  for (int i = 0; i < narr; i++)
    if (deref(&args[i])->tag != PHP_ARRAY)
      fatalf("TypeError", "%s(): Argument #%d must be of type array, %s given", fn, i + 1, type_name(deref(&args[i])));
  PArr *a = arr(deref(&args[0])), *o = new_arr(a->n + 1);
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    int keep = 1;
    for (int i = 1; i < narr && keep; i++) {
      PArr *b = arr(deref(&args[i]));
      int found = 0;
      for (int64_t f = 0; f < b->n && !found; f++) {
        if (b->vals[f].tag == PHP_UNDEF) continue;
        int m = 1;
        if (keys == 1) {
          const PV *x = &a->keys[e], *y = &b->keys[f];
          m = x->tag == y->tag && (x->tag == PHP_LONG ? x->v == y->v : str(x)->len == str(y)->len && !memcmp(str(x)->s, str(y)->s, (size_t)str(x)->len));
        } else if (keys == 2) {
          m = set_cmp(&kc, &a->keys[e], &b->keys[f]) == 0;
        }
        if (m && vals == 1) {
          PStr *x = to_str(deref(&a->vals[e])), *y = to_str(deref(&b->vals[f]));
          m = x->len == y->len && !memcmp(x->s, y->s, (size_t)x->len);
        } else if (m && vals == 2) {
          m = set_cmp(&vc, &a->vals[e], &b->vals[f]) == 0;
        }
        found = m;
      }
      keep = intersect ? found : !found;
    }
    if (keep) phprt_assign(arr_lookup_w(o, &a->keys[e]), &a->vals[e]);
  }
  set_parr(r, o);
}

/* ---- incremental hashing (hash_init): a resource of type HashContext holding the data so far */
typedef struct HashCtx {
  PStr *algo, *key;
  Buf data;
} HashCtx;

static HashCtx *hash_ctx(PV *v, const char *fn) {
  const PV *x = deref(v);
  if (x->tag != PHP_RESOURCE || strcmp(res_of(x)->type, "HashContext"))
    fatalf("TypeError", "%s(): Argument #1 ($context) must be of type HashContext, %s given", fn, type_name(x));
  return res_of(x)->dir;
}

/* ---- sscanf: %d %i %u %x %X %o %f %e %g %s %c %[set] %n %%, widths and %*suppression */
static PArr *scan_str(const char *s, int64_t len, const char *f, int *matched_all) {
  PArr *out = new_arr(4);
  int64_t i = 0;
  int failed = 0;
  *matched_all = 1;
  for (const char *p = f; *p; p++) {
    if (isspace((unsigned char)*p)) {
      while (i < len && isspace((unsigned char)s[i])) i++;
      continue;
    }
    if (*p != '%') {
      if (failed || i >= len || s[i] != *p) failed = 1;
      else i++;
      continue;
    }
    p++;
    if (*p == '%') {
      if (failed || i >= len || s[i] != '%') failed = 1;
      else i++;
      continue;
    }
    int suppress = 0;
    if (*p == '*') { suppress = 1; p++; }
    int width = 0;
    while (isdigit((unsigned char)*p)) width = width * 10 + (*p++ - '0');
    while (*p == 'l' || *p == 'h' || *p == 'L') p++;
    char conv = *p;
    char set[256];
    int negate = 0;
    if (conv == '[') {
      memset(set, 0, sizeof set);
      p++;
      if (*p == '^') { negate = 1; p++; }
      if (*p == ']') { set[(unsigned char)']'] = 1; p++; }
      for (; *p && *p != ']'; p++) {
        if (p[1] == '-' && p[2] && p[2] != ']') {
          for (int c = (unsigned char)p[0]; c <= (unsigned char)p[2]; c++) set[c] = 1;
          p += 2;
        } else {
          set[(unsigned char)*p] = 1;
        }
      }
    }
    PV v = {0};
    set_null(&v);
    if (conv == 'n') {
      if (!suppress) set_long(arr_append(out), i);
      continue;
    }
    if (!failed && conv != 'c' && conv != '[')
      while (i < len && isspace((unsigned char)s[i])) i++;
    if (failed || i >= len) {
      failed = 1;
      *matched_all = 0;
      if (!suppress) set_null(arr_append(out));
      continue;
    }
    int64_t lim = width ? (i + width < len ? i + width : len) : len;
    int64_t st = i;
    switch (conv) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
        int base = conv == 'x' || conv == 'X' ? 16 : conv == 'o' ? 8 : 10;
        if (i < lim && (s[i] == '-' || s[i] == '+')) i++;
        int64_t ds = i;
        while (i < lim && (base == 16 ? isxdigit((unsigned char)s[i]) : s[i] >= '0' && s[i] < '0' + (base > 10 ? 10 : base))) i++;
        if (i == ds) { failed = 1; i = st; break; }
        char tmp[64];
        snprintf(tmp, sizeof tmp, "%.*s", (int)(i - st), s + st);
        set_long(&v, (int64_t)strtoll(tmp, NULL, base));
        break;
      }
      case 'f': case 'e': case 'E': case 'g': {
        char tmp[128];
        snprintf(tmp, sizeof tmp, "%.*s", (int)(lim - i > 127 ? 127 : lim - i), s + i);
        char *end;
        double d = strtod(tmp, &end);
        if (end == tmp) { failed = 1; break; }
        i += end - tmp;
        set_double(&v, d);
        break;
      }
      case 's':
        while (i < lim && !isspace((unsigned char)s[i])) i++;
        set_pstr(&v, new_str(s + st, i - st));
        break;
      case 'c': {
        int64_t w = width ? width : 1;
        if (i + w > len) w = len - i;
        i += w;
        set_pstr(&v, new_str(s + st, w));
        break;
      }
      case '[':
        while (i < lim && (set[(unsigned char)s[i]] != 0) != negate) i++;
        if (i == st) { failed = 1; break; }
        set_pstr(&v, new_str(s + st, i - st));
        break;
      default:
        fatalf("ValueError", "Bad scan conversion character \"%c\"", conv);
    }
    if (failed) *matched_all = 0;
    if (!suppress) *arr_append(out) = v;
  }
  return out;
}


/* ---- processes (proc_open): a resource of type "process" */
typedef struct Proc {
  pid_t pid;
  PStr *cmd;
  int done, status;
} Proc;

extern char **environ;

static Proc *proc_arg(PV *v, const char *fn) {
  const PV *x = deref(v);
  if (x->tag != PHP_RESOURCE || strcmp(res_of(x)->type, "process"))
    fatalf("TypeError", "%s(): Argument #1 ($process) must be of type resource, %s given", fn, type_name(x));
  return res_of(x)->dir;
}

static void proc_poll(Proc *p, int block) {
  if (p->done) return;
  int st;
  pid_t w;
  do w = waitpid(p->pid, &st, block ? 0 : WNOHANG);
  while (w < 0 && errno == EINTR);
  if (w == p->pid) {
    p->done = 1;
    p->status = st;
  } else if (w < 0) {
    p->done = 1;
    p->status = 0;
  }
}

static void do_proc_open(PV *r, PV *args, int nargs) {
  const PV *cmdv = deref(&args[0]);
  const PV *specv = deref(&args[1]);
  if (specv->tag != PHP_ARRAY) fatalf("TypeError", "proc_open(): Argument #2 ($descriptor_spec) must be of type array, %s given", type_name(specv));
  PArr *spec = arr(specv);
  /* the command: an array runs the program directly, a string through /bin/sh -c */
  char **argv;
  PStr *cmdtext;
  if (cmdv->tag == PHP_ARRAY) {
    PArr *a = arr(cmdv);
    if (!a->n) fatalf("ValueError", "proc_open(): Argument #1 ($command) must have at least one element");
    argv = xalloc(sizeof(char *) * (size_t)(a->n + 1));
    int k = 0;
    for (int64_t e = 0; e < a->n; e++) {
      if (a->vals[e].tag == PHP_UNDEF) continue;
      argv[k++] = to_str(deref(&a->vals[e]))->s;
    }
    argv[k] = NULL;
    cmdtext = cstr(argv[0]); /* php's "command" of an array is the program */
  } else {
    cmdtext = to_str(cmdv);
    argv = xalloc(sizeof(char *) * 4);
    argv[0] = "sh";
    argv[1] = "-c";
    argv[2] = cmdtext->s;
    argv[3] = NULL;
  }
  const char *cwd = nargs > 3 && deref(&args[3])->tag != PHP_NULL ? to_str(deref(&args[3]))->s : NULL;
  char **envp = NULL;
  if (nargs > 4 && deref(&args[4])->tag == PHP_ARRAY) {
    PArr *ea = arr(deref(&args[4]));
    envp = xalloc(sizeof(char *) * (size_t)(ea->n + 1));
    int k = 0;
    for (int64_t e = 0; e < ea->n; e++) {
      if (ea->vals[e].tag == PHP_UNDEF) continue;
      PStr *v = to_str(deref(&ea->vals[e]));
      if (ea->keys[e].tag == PHP_STRING) {
        Buf t = {0};
        buf_put(&t, str(&ea->keys[e])->s, str(&ea->keys[e])->len);
        buf_put(&t, "=", 1);
        buf_put(&t, v->s, v->len);
        envp[k++] = buf_str(&t)->s;
      } else {
        envp[k++] = v->s;
      }
    }
    envp[k] = NULL;
  }
  /* the descriptors: [fd, child's end, parent's end (or -1), parent's mode] */
  int n = 0;
  int fds[64][3];
  char modes[64];
  for (int64_t e = 0; e < spec->n && n < 64; e++) {
    if (spec->vals[e].tag == PHP_UNDEF || spec->keys[e].tag != PHP_LONG) continue;
    int fd = (int)spec->keys[e].v;
    const PV *d = deref(&spec->vals[e]);
    int child = -1, parent = -1;
    char mode = 0;
    if (d->tag == PHP_RESOURCE && res_of(d)->fp) {
      child = dup(fileno(res_of(d)->fp));
    } else if (d->tag == PHP_ARRAY && arr(d)->n >= 1) {
      PArr *da = arr(d);
      PStr *kind = to_str(deref(&da->vals[0]));
      if (!strcmp(kind->s, "pipe")) {
        PStr *m = da->n > 1 ? to_str(deref(&da->vals[1])) : cstr("r");
        int p[2];
        if (pipe(p) != 0) {
          warnf("proc_open(): Unable to create pipe %s", strerror(errno));
          set_bool(r, 0);
          return;
        }
        if (m->s[0] == 'r') { child = p[0]; parent = p[1]; mode = 'w'; }  /* the child reads */
        else { child = p[1]; parent = p[0]; mode = 'r'; }
        fcntl(parent, F_SETFD, FD_CLOEXEC);
      } else if (!strcmp(kind->s, "file") && da->n > 2) {
        PStr *path = to_str(deref(&da->vals[1])), *m = to_str(deref(&da->vals[2]));
        int fl = m->s[0] == 'r' ? O_RDONLY : m->s[0] == 'a' ? O_WRONLY | O_CREAT | O_APPEND : O_WRONLY | O_CREAT | O_TRUNC;
        if (strchr(m->s, '+')) fl = (fl & ~(O_RDONLY | O_WRONLY)) | O_RDWR;
        child = open(phprt_fs(path->s), fl, 0666);
        if (child < 0) {
          warnf("proc_open(%s): Failed to open stream: %s", path->s, strerror(errno));
          set_bool(r, 0);
          return;
        }
      } else if (!strcmp(kind->s, "redirect") && da->n > 1) {
        int target = (int)get_long(deref(&da->vals[1]));
        for (int i = 0; i < n; i++)
          if (fds[i][0] == target) child = dup(fds[i][1]);
      } else if (!strcmp(kind->s, "null")) {
        child = open("/dev/null", O_RDWR);
      } else {
        fatalf("ValueError", "proc_open(): Argument #2 ($descriptor_spec) must contain only arrays and streams");
      }
    }
    fds[n][0] = fd;
    fds[n][1] = child;
    fds[n][2] = parent;
    modes[n] = mode;
    n++;
  }
  fflush(stdout);
  fflush(stderr);
  pid_t pid = fork();
  if (pid < 0) {
    warnf("proc_open(): Fork failed: %s", strerror(errno));
    set_bool(r, 0);
    return;
  }
  if (pid == 0) {
    /* the child: its descriptors moved out of the way first, then put in place */
    for (int i = 0; i < n; i++)
      if (fds[i][1] >= 0 && fds[i][1] < 64) {
        int moved = fcntl(fds[i][1], F_DUPFD, 64);
        close(fds[i][1]);
        fds[i][1] = moved;
      }
    for (int i = 0; i < n; i++)
      if (fds[i][1] >= 0) {
        dup2(fds[i][1], fds[i][0]);
        close(fds[i][1]);
      }
    if (cwd && chdir(phprt_fs(cwd)) != 0) _exit(127);
    if (envp) environ = envp;
    execvp(argv[0], argv);
    _exit(127);
  }
  PV *pipes = nargs > 2 ? W(&args[2]) : NULL;
  PArr *pa = new_arr(4);
  for (int i = 0; i < n; i++) {
    if (fds[i][1] >= 0) close(fds[i][1]);
    if (fds[i][2] < 0) continue;
    FILE *f = fdopen(fds[i][2], modes[i] == 'w' ? "w" : "r");
    setvbuf(f, NULL, _IONBF, 0);
    PV k = {0};
    set_long(&k, fds[i][0]);
    PRes *res = phprt_new_res(arr_lookup_w(pa, &k), f, NULL);
    res->pipe = 1;
  }
  if (pipes) set_parr(pipes, pa);
  Proc *p = xalloc(sizeof *p);
  memset(p, 0, sizeof *p);
  p->pid = pid;
  p->cmd = cmdtext;
  PRes *res = phprt_new_res(r, NULL, p);
  res->type = "process";
}

/* stream_select's arrays: the streams in A whose descriptors are in SET (keys kept) */
static int select_fill(PV *v, fd_set *set, int *maxfd) {
  PV *t = W(v);
  if (t->tag != PHP_ARRAY) return 0;
  PArr *a = arr(t);
  int cnt = 0;
  for (int64_t e = 0; e < a->n; e++) {
    const PV *x = deref(&a->vals[e]);
    if (a->vals[e].tag == PHP_UNDEF || x->tag != PHP_RESOURCE || !res_of(x)->fp || res_of(x)->closed) continue;
    int fd = fileno(res_of(x)->fp);
    FD_SET(fd, set);
    if (fd > *maxfd) *maxfd = fd;
    cnt++;
  }
  return cnt;
}

static int select_keep(PV *v, fd_set *set) {
  PV *t = W(v);
  if (t->tag != PHP_ARRAY) return 0;
  PArr *a = arr(t), *o = new_arr(a->n + 1);
  int cnt = 0;
  for (int64_t e = 0; e < a->n; e++) {
    const PV *x = deref(&a->vals[e]);
    if (a->vals[e].tag == PHP_UNDEF || x->tag != PHP_RESOURCE || !res_of(x)->fp || res_of(x)->closed) continue;
    if (FD_ISSET(fileno(res_of(x)->fp), set)) {
      phprt_assign(arr_lookup_w(o, &a->keys[e]), &a->vals[e]);
      cnt++;
    }
  }
  set_parr(t, o);
  return cnt;
}

#include "phprt_builtins_sqlite.inc"
#include "phprt_builtins_mysqli.inc"
#include "phprt_builtins_pdo_mysql.inc"
#include "phprt_builtins_fileinfo.inc"
#include "phprt_builtins_gd.inc"
#include "phprt_builtins_curl.inc"
#include "phprt_builtins_openssl.inc"
#include "phprt_builtins_password.inc"

/* stream_socket_client and fsockopen: "tcp://host:port" (or "host:port") and "unix:///path", connected within TIMEOUT
 * seconds; the descriptor, or -1 with *ERR (errno; 0 when not a system error) and MSG as php words them. No TLS. */
static int sock_connect(const char *addr, double timeout, int *err, char *msg, size_t msglen, const char *fn) {
  char scheme[32] = "tcp";
  const char *p = addr, *sep = strstr(addr, "://");
  if (sep) {
    size_t n = (size_t)(sep - addr);
    if (n >= sizeof scheme) n = sizeof scheme - 1;
    memcpy(scheme, addr, n);
    scheme[n] = 0;
    p = sep + 3;
  }
  *err = 0;
  if (!strcasecmp(scheme, "unix")) {
    struct sockaddr_un un;
    memset(&un, 0, sizeof un);
    un.sun_family = AF_UNIX;
    if (strlen(p) >= sizeof un.sun_path) {
      snprintf(msg, msglen, "socket path exceeded the maximum allowed length of %zu bytes", sizeof un.sun_path - 1);
      return -1;
    }
    strcpy(un.sun_path, p);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&un, sizeof un) == 0) return fd;
    *err = errno;
    snprintf(msg, msglen, "%s", strerror(errno));
    if (fd >= 0) close(fd);
    return -1;
  }
  if (strcasecmp(scheme, "tcp")) {
    snprintf(msg, msglen, "Unable to find the socket transport \"%s\" - did you forget to enable it when you configured PHP?",
             scheme);
    return -1;
  }
  char host[256];
  const char *port = NULL;
  size_t hl;
  if (*p == '[') {
    const char *e = strchr(p, ']');
    hl = e ? (size_t)(e - p - 1) : strlen(p + 1);
    if (hl >= sizeof host) hl = sizeof host - 1;
    memcpy(host, p + 1, hl);
    if (e && e[1] == ':') port = e + 2;
  } else {
    const char *c = strrchr(p, ':');
    hl = c ? (size_t)(c - p) : strlen(p);
    if (hl >= sizeof host) hl = sizeof host - 1;
    memcpy(host, p, hl);
    if (c) port = c + 1;
  }
  host[hl] = 0;
  if (!port || !*port) {
    snprintf(msg, msglen, "Failed to parse address \"%s\"", p);
    return -1;
  }
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_socktype = SOCK_STREAM;
  int g = getaddrinfo(host, port, &hints, &res);
  if (g) {
    snprintf(msg, msglen, "php_network_getaddresses: getaddrinfo for %s failed: %s", host, gai_strerror(g));
    warnf("%s(): %s", fn, msg);
    return -1;
  }
  int fd = -1, e = ECONNREFUSED;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, ai->ai_protocol);
    if (fd < 0) {
      e = errno;
      continue;
    }
    int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (rc != 0 && errno == EINPROGRESS) {
      struct pollfd pf = {fd, POLLOUT, 0};
      int pr = poll(&pf, 1, timeout < 0 ? -1 : (int)(timeout * 1000));
      if (pr == 1) {
        socklen_t sl = sizeof e;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &sl);
        rc = e ? -1 : 0;
      } else {
        e = pr == 0 ? ETIMEDOUT : errno;
        rc = -1;
      }
    } else if (rc != 0) {
      e = errno;
    }
    if (rc == 0) {
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
      break;
    }
    close(fd);
    fd = -1;
  }
  freeaddrinfo(res);
  if (fd < 0) {
    *err = e;
    snprintf(msg, msglen, "%s", strerror(e));
  }
  return fd;
}

/* The stream of a connected socket. php ignores SIGPIPE: a write to a peer that went away fails instead. */
static void sock_stream(PV *r, int fd) {
  signal(SIGPIPE, SIG_IGN);
  FILE *f = fdopen(fd, "r+");
  setvbuf(f, NULL, _IONBF, 0);
  PRes *res = phprt_new_res(r, f, NULL);
  res->type = "stream";
  res->pipe = 1;
  res->sock = 1;
}

static double default_socket_timeout(void) {
  if (!ini) ini = new_arr(8);
  int64_t e = arr_find_cstr(ini, "default_socket_timeout");
  return e >= 0 ? get_double(&ini->vals[e]) : 60.0;
}

int phprt_ext_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_ARRAY_INTERSECT_ASSOC: array_setop(r, args, nargs, "array_intersect_assoc", 1, 1, 1); return 1;
    case B_ARRAY_UDIFF: array_setop(r, args, nargs, "array_udiff", 0, 2, 0); return 1;
    case B_ARRAY_UINTERSECT: array_setop(r, args, nargs, "array_uintersect", 1, 2, 0); return 1;
    case B_ARRAY_DIFF_UKEY: array_setop(r, args, nargs, "array_diff_ukey", 0, 0, 2); return 1;
    case B_ARRAY_INTERSECT_UKEY: array_setop(r, args, nargs, "array_intersect_ukey", 1, 0, 2); return 1;
    case B_ARRAY_DIFF_UASSOC: array_setop(r, args, nargs, "array_diff_uassoc", 0, 1, 2); return 1;
    case B_ARRAY_INTERSECT_UASSOC: array_setop(r, args, nargs, "array_intersect_uassoc", 1, 1, 2); return 1;
    case B_ARRAY_UDIFF_ASSOC: array_setop(r, args, nargs, "array_udiff_assoc", 0, 2, 1); return 1;
    case B_ARRAY_UINTERSECT_ASSOC: array_setop(r, args, nargs, "array_uintersect_assoc", 1, 2, 1); return 1;
    case B_ARRAY_UDIFF_UASSOC: array_setop(r, args, nargs, "array_udiff_uassoc", 0, 2, 2); return 1;
    case B_ARRAY_UINTERSECT_UASSOC: array_setop(r, args, nargs, "array_uintersect_uassoc", 1, 2, 2); return 1;
    case B_ARRAY_CHANGE_KEY_CASE: {
      PArr *a = arr_arg(&args[0], "array_change_key_case", 1, "array"), *o = new_arr(a->n + 1);
      int upper = nargs > 1 && get_long(deref(&args[1])) == 1;
      for (int64_t e = 0; e < a->n; e++) {
        if (a->vals[e].tag == PHP_UNDEF) continue;
        PV k = a->keys[e];
        if (k.tag == PHP_STRING) {
          PStr *x = new_str(str(&k)->s, str(&k)->len);
          for (int64_t q = 0; q < x->len; q++) x->s[q] = (char)(upper ? toupper((unsigned char)x->s[q]) : tolower((unsigned char)x->s[q]));
          set_pstr(&k, x);
        }
        phprt_assign(arr_lookup_w(o, &k), &a->vals[e]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_SIN: case B_COS: case B_TAN: case B_ASIN: case B_ACOS: case B_ATAN: case B_SINH: case B_COSH: case B_TANH:
    case B_ASINH: case B_ACOSH: case B_ATANH: case B_LOG1P: case B_EXPM1: {
      double x = get_double(deref(&args[0])), y;
      switch (id) {
        case B_SIN: y = sin(x); break;
        case B_COS: y = cos(x); break;
        case B_TAN: y = tan(x); break;
        case B_ASIN: y = asin(x); break;
        case B_ACOS: y = acos(x); break;
        case B_ATAN: y = atan(x); break;
        case B_SINH: y = sinh(x); break;
        case B_COSH: y = cosh(x); break;
        case B_TANH: y = tanh(x); break;
        case B_ASINH: y = asinh(x); break;
        case B_ACOSH: y = acosh(x); break;
        case B_ATANH: y = atanh(x); break;
        case B_LOG1P: y = log1p(x); break;
        default: y = expm1(x);
      }
      set_double(r, y);
      return 1;
    }
    case B_ATAN2: set_double(r, atan2(get_double(deref(&args[0])), get_double(deref(&args[1])))); return 1;
    case B_MT_SRAND:
    case B_SRAND: srand48(nargs > 0 ? get_long(deref(&args[0])) : (long)time(NULL)); set_null(r); return 1;
    case B_HASH_ALGOS:
    case B_HASH_HMAC_ALGOS: {
      PArr *a = new_arr(4);
      static const char *names[] = {"md5", "sha1", "sha256", "crc32b"};
      for (int i = 0; i < (id == B_HASH_ALGOS ? 4 : 3); i++) set_pstr(arr_append(a), cstr(names[i]));
      set_parr(r, a);
      return 1;
    }
    case B_HASH_INIT: {
      HashCtx *h = xalloc(sizeof *h);
      memset(h, 0, sizeof *h);
      h->algo = to_str(deref(&args[0]));
      int64_t flags = nargs > 1 ? get_long(deref(&args[1])) : 0;
      if (flags & 1) h->key = nargs > 2 ? to_str(deref(&args[2])) : cstr("");
      const char *ok[] = {"md5", "sha1", "sha256", "crc32b"};
      int known = 0;
      for (int i = 0; i < 4; i++) known |= !strcasecmp(h->algo->s, ok[i]);
      known |= php_md(h->algo->s) != NULL;
      if (!known) fatalf("ValueError", "hash_init(): Argument #1 ($algo) must be a valid hashing algorithm");
      PRes *res = phprt_new_res(r, NULL, h);
      res->type = "HashContext";
      return 1;
    }
    case B_HASH_UPDATE: {
      HashCtx *h = hash_ctx(&args[0], "hash_update");
      PStr *d = to_str(deref(&args[1]));
      buf_put(&h->data, d->s, d->len);
      set_bool(r, 1);
      return 1;
    }
    case B_HASH_FINAL: {
      HashCtx *h = hash_ctx(&args[0], "hash_final");
      PV a[4];
      int n = 3;
      set_pstr(&a[0], h->algo);
      set_pstr(&a[1], new_str(h->data.p ? h->data.p : "", h->data.n));
      if (h->key) {
        set_pstr(&a[2], h->key);
        set_bool(&a[3], nargs > 1 && phprt_truthy(&args[1]));
        web_builtin(B_HASH_HMAC, r, a, 4);
        return 1;
      }
      set_bool(&a[2], nargs > 1 && phprt_truthy(&args[1]));
      lib_builtin(B_HASH, r, a, n);
      return 1;
    }
    case B_FILETYPE: {
      PStr *p = to_str(deref(&args[0]));
      struct stat st;
      if (lstat(phprt_fs(p->s), &st) != 0) {
        warnf("filetype(): Lstat failed for %s", p->s);
        set_bool(r, 0);
        return 1;
      }
      const char *t = S_ISDIR(st.st_mode) ? "dir" : S_ISLNK(st.st_mode) ? "link" : S_ISREG(st.st_mode) ? "file"
                      : S_ISFIFO(st.st_mode) ? "fifo" : S_ISCHR(st.st_mode) ? "char" : S_ISBLK(st.st_mode) ? "block" : "unknown";
      set_pstr(r, cstr(t));
      return 1;
    }
    case B_FILEINODE:
    case B_FILEOWNER:
    case B_FILEGROUP: {
      PStr *p = to_str(deref(&args[0]));
      struct stat st;
      if (stat(phprt_fs(p->s), &st) != 0) {
        warnf("%s(): stat failed for %s", id == B_FILEINODE ? "fileinode" : id == B_FILEOWNER ? "fileowner" : "filegroup", p->s);
        set_bool(r, 0);
        return 1;
      }
      set_long(r, id == B_FILEINODE ? (int64_t)st.st_ino : id == B_FILEOWNER ? (int64_t)st.st_uid : (int64_t)st.st_gid);
      return 1;
    }
    case B_CHOWN:
    case B_CHGRP:
    case B_LCHOWN: {
      PStr *p = to_str(deref(&args[0]));
      const PV *u = deref(&args[1]);
      long idv = -1;
      if (u->tag == PHP_LONG) idv = (long)u->v;
      else {
        PStr *nm = to_str(u);
        if (id == B_CHGRP) { struct group *g = getgrnam(nm->s); if (g) idv = (long)g->gr_gid; }
        else { struct passwd *pw = getpwnam(nm->s); if (pw) idv = (long)pw->pw_uid; }
      }
      if (idv < 0) { set_bool(r, 0); return 1; }
      int rc = id == B_CHGRP ? chown(phprt_fs(p->s), (uid_t)-1, (gid_t)idv) : id == B_CHOWN ? chown(phprt_fs(p->s), (uid_t)idv, (gid_t)-1) : lchown(phprt_fs(p->s), (uid_t)idv, (gid_t)-1);
      if (rc != 0) warnf("%s(): %s", id == B_CHGRP ? "chgrp" : id == B_CHOWN ? "chown" : "lchown", strerror(errno));
      set_bool(r, rc == 0);
      return 1;
    }
    case B_FPASSTHRU: {
      PRes *s = stream_arg(&args[0], "fpassthru");
      char chunk[8192];
      size_t n;
      int64_t total = 0;
      while ((n = fread(chunk, 1, sizeof chunk, s->fp)) > 0) {
        phprt_out(chunk, (int64_t)n);
        total += (int64_t)n;
      }
      set_long(r, total);
      return 1;
    }
    case B_STREAM_COPY_TO_STREAM: {
      PRes *from = stream_arg(&args[0], "stream_copy_to_stream"), *to = stream_arg(&args[1], "stream_copy_to_stream");
      int64_t max = nargs > 2 && deref(&args[2])->tag != PHP_NULL ? get_long(deref(&args[2])) : -1;
      if (nargs > 3) fseek(from->fp, (long)get_long(deref(&args[3])), SEEK_SET);
      char chunk[8192];
      int64_t total = 0;
      while (max < 0 || total < max) {
        size_t want = sizeof chunk;
        if (max >= 0 && (int64_t)want > max - total) want = (size_t)(max - total);
        size_t n = fread(chunk, 1, want, from->fp);
        if (!n) break;
        if (to->fp == stdout) phprt_out(chunk, (int64_t)n);
        else fwrite(chunk, 1, n, to->fp);
        total += (int64_t)n;
      }
      set_long(r, total);
      return 1;
    }
    case B_QUOTED_PRINTABLE_DECODE: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        if (s->s[i] == '=' && i + 2 < s->len + 0 && isxdigit((unsigned char)s->s[i + 1]) && isxdigit((unsigned char)s->s[i + 2])) {
          char hx[3] = {s->s[i + 1], s->s[i + 2], 0};
          char c = (char)strtol(hx, NULL, 16);
          buf_put(&b, &c, 1);
          i += 2;
        } else if (s->s[i] == '=' && (i + 1 < s->len && (s->s[i + 1] == '\r' || s->s[i + 1] == '\n'))) {
          i++;
          if (s->s[i] == '\r' && i + 1 < s->len && s->s[i + 1] == '\n') i++;
        } else {
          buf_put(&b, &s->s[i], 1);
        }
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_QUOTED_PRINTABLE_ENCODE: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      int col = 0;
      for (int64_t i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->s[i];
        if (c == '\r' && i + 1 < s->len && s->s[i + 1] == '\n') {
          buf_puts(&b, "\r\n");
          i++;
          col = 0;
          continue;
        }
        int enc = c < 32 || c == '=' || c >= 127 || ((c == ' ' || c == '\t') && (i + 1 == s->len || s->s[i + 1] == '\r' || s->s[i + 1] == '\n'));
        int w = enc ? 3 : 1;
        if (col + w > 75) {
          buf_puts(&b, "=\r\n");
          col = 0;
        }
        if (enc) {
          char t[4];
          snprintf(t, sizeof t, "=%02X", c);
          buf_put(&b, t, 3);
        } else {
          buf_put(&b, (char *)&c, 1);
        }
        col += w;
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_SSCANF:
    case B_FSCANF: {
      PStr *in;
      if (id == B_FSCANF) {
        PRes *res = stream_arg(&args[0], "fscanf");
        Buf line = {0};
        int c;
        while ((c = fgetc(res->fp)) != EOF) {
          char ch = (char)c;
          buf_put(&line, &ch, 1);
          if (ch == '\n') break;
        }
        if (!line.n) { set_bool(r, 0); return 1; }
        in = buf_str(&line);
      } else {
        in = to_str(deref(&args[0]));
      }
      PStr *f = to_str(deref(&args[1]));
      int all;
      PArr *vals = scan_str(in->s, in->len, f->s, &all);
      if (nargs <= 2) {
        if (in->len == 0 && id == B_SSCANF) set_long(r, -1);
        else set_parr(r, vals);
        return 1;
      }
      int64_t assigned = 0;
      for (int i = 2; i < nargs && i - 2 < vals->n; i++) {
        if (vals->vals[i - 2].tag == PHP_NULL) continue;
        phprt_assign(W(&args[i]), &vals->vals[i - 2]);
        assigned++;
      }
      set_long(r, in->len == 0 ? -1 : assigned);
      return 1;
    }
    case B_STREAM_SET_CHUNK_SIZE: {
      stream_arg(&args[0], "stream_set_chunk_size");
      int64_t n = get_long(deref(&args[1]));
      if (n <= 0) fatalf("ValueError", "stream_set_chunk_size(): Argument #2 ($size) must be greater than 0");
      set_long(r, 8192);
      return 1;
    }
    case B_STREAM_SET_READ_BUFFER:
    case B_STREAM_SET_WRITE_BUFFER: {
      PRes *s = stream_arg(&args[0], id == B_STREAM_SET_READ_BUFFER ? "stream_set_read_buffer" : "stream_set_write_buffer");
      int64_t n = get_long(deref(&args[1]));
      if (id == B_STREAM_SET_WRITE_BUFFER && s->fp && s->fp != stdout) setvbuf(s->fp, NULL, n ? _IOFBF : _IONBF, n ? (size_t)n : 0);
      set_long(r, 0);
      return 1;
    }
    case B_STREAM_RESOLVE_INCLUDE_PATH: {
      PStr *p = to_str(deref(&args[0]));
      char buf[PATH_MAX];
      if (p->len && realpath(phprt_fs(p->s), buf)) {
        phprt_fs_back(buf, sizeof buf);
        set_pstr(r, cstr(buf));
      }
      else set_bool(r, 0);
      return 1;
    }
    case B_STREAM_CONTEXT_SET_OPTION: set_bool(r, 1); return 1;
    case B_STREAM_CONTEXT_GET_OPTIONS: set_parr(r, new_arr(1)); return 1;
    case B_STREAM_GET_WRAPPERS: {
      PArr *a = new_arr(4);
      static const char *w[] = {"php", "file"};
      for (int i = 0; i < 2; i++) set_pstr(arr_append(a), cstr(w[i]));
      set_parr(r, a);
      return 1;
    }
    case B_GET_CFG_VAR: set_bool(r, 0); return 1;
    case B_CONNECTION_ABORTED: set_long(r, 0); return 1;
    case B_CONNECTION_STATUS: set_long(r, 0); return 1;
    case B_POSIX_GETPID: set_long(r, (int64_t)getpid()); return 1;
    case B_PROC_OPEN: do_proc_open(r, args, nargs); return 1;
    case B_PROC_CLOSE: {
      const PV *x = deref(&args[0]);
      Proc *p = proc_arg(&args[0], "proc_close");
      proc_poll(p, 1);
      res_of(x)->closed = 1;
      res_of(x)->type = "Unknown";
      set_long(r, WIFEXITED(p->status) ? WEXITSTATUS(p->status) : -1);
      return 1;
    }
    case B_PROC_GET_STATUS: {
      Proc *p = proc_arg(&args[0], "proc_get_status");
      proc_poll(p, 0);
      PArr *a = new_arr(8);
      set_pstr(arr_set_cstr(a, "command"), p->cmd);
      set_long(arr_set_cstr(a, "pid"), p->pid);
      set_bool(arr_set_cstr(a, "running"), !p->done);
      set_bool(arr_set_cstr(a, "signaled"), p->done && WIFSIGNALED(p->status));
      set_bool(arr_set_cstr(a, "stopped"), 0);
      set_long(arr_set_cstr(a, "exitcode"), p->done && WIFEXITED(p->status) ? WEXITSTATUS(p->status) : -1);
      set_long(arr_set_cstr(a, "termsig"), p->done && WIFSIGNALED(p->status) ? WTERMSIG(p->status) : 0);
      set_long(arr_set_cstr(a, "stopsig"), 0);
      set_parr(r, a);
      return 1;
    }
    case B_PROC_TERMINATE: {
      Proc *p = proc_arg(&args[0], "proc_terminate");
      int sig = nargs > 1 ? (int)get_long(deref(&args[1])) : SIGTERM;
      set_bool(r, !p->done && kill(p->pid, sig) == 0);
      return 1;
    }
    case B_PROC_NICE: set_bool(r, nice((int)get_long(deref(&args[0]))) != -1 || errno == 0); return 1;
    case B_STREAM_SELECT: {
      fd_set rs, ws, es;
      FD_ZERO(&rs);
      FD_ZERO(&ws);
      FD_ZERO(&es);
      int maxfd = -1;
      select_fill(&args[0], &rs, &maxfd);
      select_fill(&args[1], &ws, &maxfd);
      select_fill(&args[2], &es, &maxfd);
      struct timeval tv, *tp = NULL;
      if (nargs > 3 && deref(&args[3])->tag != PHP_NULL) {
        tv.tv_sec = (time_t)get_long(deref(&args[3]));
        tv.tv_usec = nargs > 4 && deref(&args[4])->tag != PHP_NULL ? (suseconds_t)get_long(deref(&args[4])) : 0;
        tp = &tv;
      }
      int k;
      do k = select(maxfd + 1, &rs, &ws, &es, tp);
      while (k < 0 && errno == EINTR);
      if (k < 0) {
        warnf("stream_select(): Unable to select [%d]: %s (max_fd=%d)", errno, strerror(errno), maxfd);
        set_bool(r, 0);
        return 1;
      }
      int cnt = select_keep(&args[0], &rs) + select_keep(&args[1], &ws) + select_keep(&args[2], &es);
      set_long(r, cnt);
      return 1;
    }
    case B_PHPINFO: {
      /* the CLI's text form, the general part only */
      struct utsname u;
      uname(&u);
      char b[2048];
      snprintf(b, sizeof b, "phpinfo()\nPHP Version => %s\n\nSystem => %s %s %s %s %s\nServer API => Command Line Interface\n"
               "Virtual Directory Support => disabled\nConfiguration File (php.ini) Path => \nLoaded Configuration File => (none)\n"
               "PHP API => 20230831\nPHP Extension => 20230831\nZend Extension => 420230831\nDebug Build => no\n"
               "Thread Safety => disabled\nZend Signal Handling => enabled\nZend Memory Manager => enabled\n\n",
               "8.3.6", u.sysname, u.nodename, u.release, u.version, u.machine);
      phprt_out(b, (int64_t)strlen(b));
      set_bool(r, 1);
      return 1;
    }
    case B_ERROR_GET_LAST: {
      if (!last_err_msg) {
        set_null(r);
        return 1;
      }
      PArr *a = new_arr(4);
      set_long(arr_set_cstr(a, "type"), last_err_type);
      set_pstr(arr_set_cstr(a, "message"), last_err_msg);
      set_pstr(arr_set_cstr(a, "file"), cstr(last_err_file ? last_err_file : ""));
      set_long(arr_set_cstr(a, "line"), last_err_line);
      set_parr(r, a);
      return 1;
    }
    case B_ERROR_CLEAR_LAST: last_err_msg = NULL; set_null(r); return 1;
    case B_ICONV: {
      PStr *from = to_str(deref(&args[0])), *to = to_str(deref(&args[1])), *s = to_str(deref(&args[2]));
      int ig1, tr1, ig, tr;
      int f = enc_of(from->s, &ig1, &tr1), t = enc_of(to->s, &ig, &tr);
      if (f < 0 || t < 0) {
        warnf("iconv(): Wrong encoding, conversion from \"%s\" to \"%s\" is not allowed", from->s, to->s);
        set_bool(r, 0);
        return 1;
      }
      PStr *out = convert_enc(s, f == 3 ? 1 : f, t == 3 ? 1 : t, ig, tr, 0);
      if (!out) {
        noticef("iconv(): Detected an illegal character in input string");
        set_bool(r, 0);
      } else {
        set_pstr(r, out);
      }
      return 1;
    }
    case B_SLEEP: {
      int64_t s = get_long(deref(&args[0]));
      if (s < 0) fatalf("ValueError", "sleep(): Argument #1 ($seconds) must be greater than or equal to 0");
      sleep((unsigned)s);
      set_long(r, 0);
      return 1;
    }
    case B_ESCAPESHELLARG: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      buf_put(&b, "'", 1);
      for (int64_t i = 0; i < s->len; i++) {
        if (s->s[i] == '\'') buf_puts(&b, "'\\''");
        else buf_put(&b, &s->s[i], 1);
      }
      buf_put(&b, "'", 1);
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_ESCAPESHELLCMD: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (strchr("#&;`|*?~<>^()[]{}$\\,\x0A\xFF'\"", c) && c) buf_put(&b, "\\", 1);
        buf_put(&b, &c, 1);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_CLEARSTATCACHE: set_null(r); return 1;
    case B_SETLOCALE: {
      /* only the C locale: "0" asks, "", "C" and "POSIX" set it */
      int ok = 0;
      for (int i = 1; i < nargs && !ok; i++) {
        const PV *v = deref(&args[i]);
        PArr *list = v->tag == PHP_ARRAY ? arr(v) : NULL;
        int64_t cnt = list ? list->n : 1;
        for (int64_t e = 0; e < cnt && !ok; e++) {
          PStr *s = to_str(list ? deref(&list->vals[e]) : v);
          if (!strcmp(s->s, "0") || !strcmp(s->s, "") || !strcmp(s->s, "C") || !strcmp(s->s, "POSIX")) ok = 1;
        }
      }
      if (ok) set_pstr(r, cstr("C"));
      else set_bool(r, 0);
      return 1;
    }
    case B_UMASK: {
      mode_t old = umask(0);
      umask(nargs > 0 && deref(&args[0])->tag != PHP_NULL ? (mode_t)get_long(deref(&args[0])) : old);
      set_long(r, old);
      return 1;
    }
    case B_CHDIR: {
      PStr *d = to_str(deref(&args[0]));
      if (chdir(phprt_fs(d->s)) != 0) {
        warnf("chdir(): %s (errno %d)", strerror(errno), errno);
        set_bool(r, 0);
      } else {
        set_bool(r, 1);
      }
      return 1;
    }
    case B_SYMLINK:
    case B_LINK: {
      PStr *t = to_str(deref(&args[0])), *l = to_str(deref(&args[1]));
      int rc = id == B_SYMLINK ? symlink(phprt_fs(t->s), phprt_fs(l->s)) : link(phprt_fs(t->s), phprt_fs(l->s));
      if (rc != 0) warnf("%s(): %s", id == B_SYMLINK ? "symlink" : "link", strerror(errno));
      set_bool(r, rc == 0);
      return 1;
    }
    case B_READLINK: {
      PStr *p = to_str(deref(&args[0]));
      char buf[4096];
      ssize_t n = readlink(phprt_fs(p->s), buf, sizeof buf);
      if (n < 0) {
        warnf("readlink(): %s", strerror(errno));
        set_bool(r, 0);
      } else {
        if ((size_t)n < sizeof buf) {
          buf[n] = 0;
          phprt_fs_back(buf, sizeof buf);
          n = (ssize_t)strlen(buf);
        }
        set_pstr(r, new_str(buf, n));
      }
      return 1;
    }
    case B_STAT:
    case B_LSTAT: {
      PStr *p = to_str(deref(&args[0]));
      struct stat st;
      if ((id == B_STAT ? stat(phprt_fs(p->s), &st) : lstat(phprt_fs(p->s), &st)) != 0) {
        warnf("%s(): %s failed for %s", id == B_STAT ? "stat" : "lstat", id == B_STAT ? "stat" : "Lstat", p->s);
        set_bool(r, 0);
      } else {
        stat_array(r, &st);
      }
      return 1;
    }
    case B_FSTAT: {
      PRes *s = stream_arg(&args[0], "fstat");
      struct stat st;
      fflush(s->fp);
      if (fstat(fileno(s->fp), &st) != 0) set_bool(r, 0);
      else stat_array(r, &st);
      return 1;
    }
    case B_TMPFILE: {
      FILE *f = tmpfile();
      if (!f) set_bool(r, 0);
      else phprt_new_res(r, f, NULL);
      return 1;
    }
    case B_HRTIME: {
      struct timespec ts;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      if (nargs > 0 && phprt_truthy(&args[0])) {
        set_long(r, (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec);
      } else {
        PArr *a = new_arr(2);
        set_long(arr_append(a), ts.tv_sec);
        set_long(arr_append(a), ts.tv_nsec);
        set_parr(r, a);
      }
      return 1;
    }
    case B_GC_ENABLE:
    case B_GC_DISABLE: set_null(r); return 1;
    case B_GC_ENABLED: set_bool(r, 1); return 1;
    case B_LEVENSHTEIN: {
      PStr *a = to_str(deref(&args[0])), *b = to_str(deref(&args[1]));
      int64_t ins = nargs > 2 ? get_long(deref(&args[2])) : 1, rep = nargs > 3 ? get_long(deref(&args[3])) : 1,
              del = nargs > 4 ? get_long(deref(&args[4])) : 1;
      int64_t *row = xalloc(sizeof(int64_t) * (size_t)(b->len + 1));
      for (int64_t j = 0; j <= b->len; j++) row[j] = j * ins;
      for (int64_t i = 0; i < a->len; i++) {
        int64_t prev = row[0];
        row[0] = (i + 1) * del;
        for (int64_t j = 0; j < b->len; j++) {
          int64_t c0 = prev + (a->s[i] == b->s[j] ? 0 : rep);
          int64_t c1 = row[j + 1] + del, c2 = row[j] + ins;
          prev = row[j + 1];
          row[j + 1] = c0 < c1 ? (c0 < c2 ? c0 : c2) : (c1 < c2 ? c1 : c2);
        }
      }
      set_long(r, row[b->len]);
      free(row);
      return 1;
    }
    case B_ITERATOR_COUNT: {
      const PV *x = deref(&args[0]);
      if (x->tag == PHP_ARRAY) {
        int64_t c = 0;
        for (int64_t e = 0; e < arr(x)->n; e++) c += arr(x)->vals[e].tag != PHP_UNDEF;
        set_long(r, c);
      }
      else set_long(r, iter_entries(&args[0], "iterator_count", 0)->n);
      return 1;
    }
    case B_ITERATOR_APPLY: {
      PArr *items = iter_entries(&args[0], "iterator_apply", 0);
      PCall c;
      phprt_resolve_callable(&c, &args[1]);
      PArr *cargs = nargs > 2 && deref(&args[2])->tag == PHP_ARRAY ? arr(deref(&args[2])) : NULL;
      int64_t n = 0;
      for (int64_t e = 0; e < items->n; e++) {
        PV ret = {0};
        memset(&ret, 0, sizeof ret);
        PV list = {0};
        if (cargs) set_parr(&list, cargs);
        else set_parr(&list, new_arr(0));
        phprt_call_spread(&c, &ret, &list);
        n++;
        if (!phprt_truthy(&ret)) break;
      }
      set_long(r, n);
      return 1;
    }
    case B_JSON_VALIDATE: {
      PV a[1];
      a[0] = args[0];
      PV out = {0};
      memset(&out, 0, sizeof out);
      json_builtin(B_JSON_DECODE, &out, a, 1);
      int ok = json_error == 0;
      set_bool(r, ok);
      return 1;
    }
    case B_BASE_CONVERT: {
      PStr *s = to_str(deref(&args[0]));
      int64_t from = get_long(deref(&args[1])), to = get_long(deref(&args[2]));
      if (from < 2 || from > 36) fatalf("ValueError", "base_convert(): Argument #2 ($from_base) must be between 2 and 36 (inclusive)");
      if (to < 2 || to > 36) fatalf("ValueError", "base_convert(): Argument #3 ($to_base) must be between 2 and 36 (inclusive)");
      uint64_t v = 0;
      for (int64_t i = 0; i < s->len; i++) {
        int c = tolower((unsigned char)s->s[i]);
        int d = isdigit(c) ? c - '0' : isalpha(c) ? c - 'a' + 10 : 99;
        if (d >= from) continue;
        v = v * (uint64_t)from + (uint64_t)d;
      }
      char buf[80];
      int k = 79;
      buf[k] = 0;
      do {
        buf[--k] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % (uint64_t)to];
        v /= (uint64_t)to;
      } while (v);
      set_pstr(r, cstr(buf + k));
      return 1;
    }
    case B_COUNT_CHARS: {
      PStr *s = to_str(deref(&args[0]));
      int64_t mode = nargs > 1 ? get_long(deref(&args[1])) : 0;
      int64_t counts[256] = {0};
      for (int64_t i = 0; i < s->len; i++) counts[(unsigned char)s->s[i]]++;
      if (mode == 3 || mode == 4) {
        Buf b = {0};
        for (int c = 0; c < 256; c++)
          if ((counts[c] != 0) == (mode == 3)) {
            char ch = (char)c;
            buf_put(&b, &ch, 1);
          }
        set_pstr(r, buf_str(&b));
        return 1;
      }
      PArr *a = new_arr(256);
      for (int c = 0; c < 256; c++) {
        if (mode == 1 && !counts[c]) continue;
        if (mode == 2 && counts[c]) continue;
        PV k = {0};
        set_long(&k, c);
        set_long(arr_lookup_w(a, &k), counts[c]);
      }
      set_parr(r, a);
      return 1;
    }
    case B_STR_GETCSV: {
      PStr *s = to_str(deref(&args[0]));
      int64_t pos = 0;
      PArr *a = csv_parse(s->s, s->len, &pos, opt_char(args, nargs, 1, ','), opt_char(args, nargs, 2, '"'),
                          opt_char(args, nargs, 3, '\\'));
      if (s->len == 0) {
        a = new_arr(1);
        set_null(arr_append(a));
      }
      set_parr(r, a);
      return 1;
    }
    case B_FGETCSV: {
      PRes *res = stream_arg(&args[0], "fgetcsv");
      char sep = opt_char(args, nargs, 2, ','), enc = opt_char(args, nargs, 3, '"'), esc = opt_char(args, nargs, 4, '\\');
      /* a record: lines until the quotes balance */
      Buf line = {0};
      int c, inq = 0, any = 0;
      while ((c = fgetc(res->fp)) != EOF) {
        any = 1;
        char ch = (char)c;
        buf_put(&line, &ch, 1);
        if (ch == enc) inq = !inq;
        if (ch == '\n' && !inq) break;
      }
      if (!any) {
        set_bool(r, 0);
        return 1;
      }
      int64_t pos = 0;
      if (line.n == 1 && line.p[0] == '\n') {
        PArr *a = new_arr(1);
        set_null(arr_append(a));
        set_parr(r, a);
        return 1;
      }
      set_parr(r, csv_parse(line.p, line.n, &pos, sep, enc, esc));
      return 1;
    }
    case B_FPUTCSV: {
      PRes *res = stream_arg(&args[0], "fputcsv");
      const PV *f = deref(&args[1]);
      Buf b = {0};
      char esc[2] = {opt_char(args, nargs, 4, '\\'), 0};
      PStr *eol = nargs > 5 ? to_str(deref(&args[5])) : cstr("\n");
      csv_row(&b, f->tag == PHP_ARRAY ? arr(f) : new_arr(0), opt_char(args, nargs, 2, ','), opt_char(args, nargs, 3, '"'), esc, eol->s);
      size_t w = fwrite(b.p, 1, (size_t)b.n, res->fp);
      set_long(r, (int64_t)w);
      free(b.p);
      return 1;
    }
    case B_GET_DECLARED_CLASSES: class_names(r, 0); return 1;
    case B_GET_DECLARED_INTERFACES: class_names(r, 1); return 1;
    case B_GET_DECLARED_TRAITS: class_names(r, 2); return 1;
    case B_GET_DEFINED_FUNCTIONS: {
      PArr *a = new_arr(2), *internal = new_arr(256), *user = new_arr(16);
      for (int i = 0; builtin_name(i); i++)
        if (strncmp(builtin_name(i), "__phprt_", 8)) set_pstr(arr_append(internal), cstr(builtin_name(i)));
      PArr *fs = phprt_all_functions();
      for (int64_t e = 0; fs && e < fs->n; e++)
        if (fs->vals[e].tag != PHP_UNDEF) *arr_append(user) = fs->keys[e];
      set_parr(arr_set_cstr(a, "internal"), internal);
      set_parr(arr_set_cstr(a, "user"), user);
      set_parr(r, a);
      return 1;
    }
    case B_GET_DEFINED_CONSTANTS: {
      PArr *cs = phprt_all_constants(), *a = new_arr(cs ? cs->n + 1 : 1);
      for (int64_t e = 0; cs && e < cs->n; e++)
        if (cs->vals[e].tag != PHP_UNDEF) *arr_lookup_w(a, &cs->keys[e]) = pv_copy(deref(&cs->vals[e]));
      if (nargs > 0 && phprt_truthy(&args[0])) {
        PArr *g = new_arr(1);
        set_parr(arr_set_cstr(g, "Core"), a);
        a = g;
      }
      set_parr(r, a);
      return 1;
    }
    case B_HASH_FILE: {
      int fi = 1;
      PStr *p = to_str(deref(&args[fi]));
      FILE *f = fopen(phprt_fs(p->s), "rb");
      if (!f) {
        warnf("hash_file(%s): Failed to open stream: %s", p->s, strerror(errno));
        set_bool(r, 0);
        return 1;
      }
      Buf b = {0};
      char chunk[8192];
      size_t n;
      while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) buf_put(&b, chunk, (int64_t)n);
      fclose(f);
      PV a[3];
      a[0] = *deref(&args[0]);
      set_pstr(&a[1], buf_str(&b));
      int raw = nargs > fi + 1 && phprt_truthy(&args[fi + 1]);
      set_bool(&a[2], raw);
      lib_builtin(B_HASH, r, a, 3);
      return 1;
    }
    case B_STREAM_GET_META_DATA: {
      PRes *s = stream_arg(&args[0], "stream_get_meta_data");
      PArr *a = new_arr(10);
      set_bool(arr_set_cstr(a, "timed_out"), s->timed_out);
      set_bool(arr_set_cstr(a, "blocked"), !s->nonblock);
      set_bool(arr_set_cstr(a, "eof"), s->eof || (s->fp && feof(s->fp)));
      if (s->sock) {
        set_pstr(arr_set_cstr(a, "stream_type"), cstr("tcp_socket/ssl"));
        set_pstr(arr_set_cstr(a, "mode"), cstr("r+"));
        set_long(arr_set_cstr(a, "unread_bytes"), 0);
        set_bool(arr_set_cstr(a, "seekable"), 0);
        set_parr(r, a);
        return 1;
      }
      int std = s->fp == stdin || s->fp == stdout || s->fp == stderr;
      set_pstr(arr_set_cstr(a, "wrapper_type"), cstr(std ? "PHP" : "plainfile"));
      set_pstr(arr_set_cstr(a, "stream_type"), cstr("STDIO"));
      set_pstr(arr_set_cstr(a, "mode"), cstr(s->fp == stdin ? "rb" : std ? "wb" : "r+b"));
      set_long(arr_set_cstr(a, "unread_bytes"), 0);
      set_bool(arr_set_cstr(a, "seekable"), !std);
      set_pstr(arr_set_cstr(a, "uri"), cstr(s->fp == stdin ? "php://stdin" : s->fp == stdout ? "php://stdout" : s->fp == stderr ? "php://stderr" : ""));
      set_parr(r, a);
      return 1;
    }
    case B_STREAM_SET_BLOCKING:
    case B_STREAM_SET_TIMEOUT: {
      PRes *s = stream_arg(&args[0], id == B_STREAM_SET_BLOCKING ? "stream_set_blocking" : "stream_set_timeout");
      if (s->sock && s->fp) {
        int fd = fileno(s->fp);
        if (id == B_STREAM_SET_BLOCKING) {
          s->nonblock = !phprt_truthy(&args[1]);
          int fl = fcntl(fd, F_GETFL);
          fcntl(fd, F_SETFL, s->nonblock ? fl | O_NONBLOCK : fl & ~O_NONBLOCK);
        } else {
          struct timeval tv = {(time_t)get_long(deref(&args[1])), nargs > 2 ? (suseconds_t)get_long(deref(&args[2])) : 0};
          setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        }
      }
      set_bool(r, 1);
      return 1;
    }
    case B_STREAM_CONTEXT_CREATE: {
      PRes *res = phprt_new_res(r, NULL, NULL);
      res->type = "stream-context";
      return 1;
    }
    case B_STREAM_IS_LOCAL: {
      const PV *v = deref(&args[0]);
      if (v->tag == PHP_RESOURCE) set_bool(r, 1);
      else {
        PStr *s = to_str(v);
        set_bool(r, !strstr(s->s, "://") || !strncmp(s->s, "file://", 7));
      }
      return 1;
    }
    case B_INET_PTON: {
      PStr *s = to_str(deref(&args[0]));
      unsigned char out[16];
      if (inet_pton(AF_INET, s->s, out) == 1) set_pstr(r, new_str((char *)out, 4));
      else if (inet_pton(AF_INET6, s->s, out) == 1) set_pstr(r, new_str((char *)out, 16));
      else set_bool(r, 0);
      return 1;
    }
    case B_INET_NTOP: {
      PStr *s = to_str(deref(&args[0]));
      char buf[64];
      if (s->len == 4 && inet_ntop(AF_INET, s->s, buf, sizeof buf)) set_pstr(r, cstr(buf));
      else if (s->len == 16 && inet_ntop(AF_INET6, s->s, buf, sizeof buf)) set_pstr(r, cstr(buf));
      else set_bool(r, 0);
      return 1;
    }
    case B_PACK: do_pack(r, args, nargs); return 1;
    case B_UNPACK: do_unpack(r, args, nargs); return 1;
    case B_SHELL_EXEC: {
      int st;
      PStr *out = run_shell(to_str(deref(&args[0]))->s, &st, 0);
      if (!out || out->len == 0) set_null(r);
      else set_pstr(r, out);
      return 1;
    }
    case B_EXEC:
    case B_SYSTEM:
    case B_PASSTHRU: {
      int st = -1;
      PStr *out = run_shell(to_str(deref(&args[0]))->s, &st, id != B_EXEC);
      if (!out) {
        set_bool(r, 0);
        return 1;
      }
      /* the lines, without trailing whitespace; the last one is the result */
      PArr *lines = NULL;
      if (id == B_EXEC && nargs > 1) {
        PV *o = W(&args[1]);
        if (o->tag != PHP_ARRAY) set_parr(o, new_arr(4));
        lines = arr(o);
      }
      PStr *last = cstr("");
      int64_t start = 0;
      for (int64_t i = 0; i <= out->len; i++) {
        if (i == out->len || out->s[i] == '\n') {
          if (i == out->len && i == start) break;
          int64_t e = i;
          while (e > start && isspace((unsigned char)out->s[e - 1])) e--;
          last = new_str(out->s + start, e - start);
          if (lines) set_pstr(arr_append(lines), last);
          start = i + 1;
        }
      }
      int rc_arg = id == B_EXEC ? 2 : 1;
      if (nargs > rc_arg) set_long(W(&args[rc_arg]), st);
      if (id == B_PASSTHRU) set_null(r);
      else set_pstr(r, last);
      return 1;
    }
    case B_STREAM_SOCKET_CLIENT:
    case B_FSOCKOPEN: {
      int fs = id == B_FSOCKOPEN;
      const char *fn = fs ? "fsockopen" : "stream_socket_client";
      PStr *a0 = to_str(deref(&args[0]));
      char addr[1024];
      int64_t port = fs && nargs > 1 ? get_long(deref(&args[1])) : -1;
      if (port > 0) snprintf(addr, sizeof addr, "%s:%lld", a0->s, (long long)port);
      else snprintf(addr, sizeof addr, "%s", a0->s);
      int ti = fs ? 4 : 3, ei = fs ? 2 : 1;
      double timeout = nargs > ti && deref(&args[ti])->tag != PHP_NULL ? get_double(deref(&args[ti])) : default_socket_timeout();
      char msg[512];
      int err = 0;
      int fd = sock_connect(addr, timeout, &err, msg, sizeof msg, fn);
      if (nargs > ei) set_long(W(&args[ei]), err);
      if (nargs > ei + 1) set_pstr(W(&args[ei + 1]), cstr(fd < 0 ? msg : ""));
      if (fd < 0) {
        warnf("%s(): Unable to connect to %s (%s)", fn, addr, msg);
        set_bool(r, 0);
        return 1;
      }
      sock_stream(r, fd);
      return 1;
    }
    case B_POPEN: {
      PStr *cmd = to_str(deref(&args[0])), *mode = to_str(deref(&args[1]));
      fflush(stdout);
      FILE *f = popen(cmd->s, strchr(mode->s, 'w') ? "w" : "r");
      if (!f) set_bool(r, 0);
      else {
        PRes *res = phprt_new_res(r, f, NULL);
        res->dir_kind = 3; /* a pipe: pclose */
      }
      return 1;
    }
    case B_PCLOSE: {
      PRes *s = stream_arg(&args[0], "pclose");
      int st = pclose(s->fp);
      s->closed = 1;
      s->type = "Unknown";
      set_long(r, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
      return 1;
    }
    case B_FLOCK: {
      PRes *s = stream_arg(&args[0], "flock");
      int64_t op = get_long(deref(&args[1]));
      int o = (op & 3) == 1 ? LOCK_SH : (op & 3) == 2 ? LOCK_EX : LOCK_UN;
      if (op & 4) o |= LOCK_NB;
      set_bool(r, flock(fileno(s->fp), o) == 0);
      return 1;
    }
    case B_PHP_UNAME: {
      struct utsname u;
      uname(&u);
      const char *mode = nargs > 0 ? to_str(deref(&args[0]))->s : "a";
      char buf[1024];
      switch (mode[0]) {
        case 's': set_pstr(r, cstr(u.sysname)); break;
        case 'n': set_pstr(r, cstr(u.nodename)); break;
        case 'r': set_pstr(r, cstr(u.release)); break;
        case 'v': set_pstr(r, cstr(u.version)); break;
        case 'm': set_pstr(r, cstr(u.machine)); break;
        default:
          snprintf(buf, sizeof buf, "%s %s %s %s %s", u.sysname, u.nodename, u.release, u.version, u.machine);
          set_pstr(r, cstr(buf));
      }
      return 1;
    }
    case B_SIMILAR_TEXT: {
      PStr *a = to_str(deref(&args[0])), *b = to_str(deref(&args[1]));
      /* php's: the longest common substring, then the same on each side, recursively */
      int64_t sim = 0;
      struct { int64_t a0, a1, b0, b1; } stack[256];
      int sp = 0;
      stack[sp].a0 = 0; stack[sp].a1 = a->len; stack[sp].b0 = 0; stack[sp].b1 = b->len; sp++;
      while (sp > 0) {
        sp--;
        int64_t a0 = stack[sp].a0, a1 = stack[sp].a1, b0 = stack[sp].b0, b1 = stack[sp].b1;
        int64_t best = 0, pa = 0, pb = 0;
        for (int64_t i = a0; i < a1; i++)
          for (int64_t j = b0; j < b1; j++) {
            int64_t k = 0;
            while (i + k < a1 && j + k < b1 && a->s[i + k] == b->s[j + k]) k++;
            if (k > best) { best = k; pa = i; pb = j; }
          }
        if (!best) continue;
        sim += best;
        if (sp < 254) {
          if (pa > a0 && pb > b0) { stack[sp].a0 = a0; stack[sp].a1 = pa; stack[sp].b0 = b0; stack[sp].b1 = pb; sp++; }
          if (pa + best < a1 && pb + best < b1) {
            stack[sp].a0 = pa + best; stack[sp].a1 = a1; stack[sp].b0 = pb + best; stack[sp].b1 = b1; sp++;
          }
        }
      }
      if (nargs > 2) {
        int64_t tot = a->len + b->len;
        set_double(W(&args[2]), tot ? sim * 2.0 * 100.0 / (double)tot : 0.0);
      }
      set_long(r, sim);
      return 1;
    }
    case B_SOUNDEX: {
      PStr *s = to_str(deref(&args[0]));
      static const char codes[] = "01230120022455012623010202";
      char out[5] = "0000";
      int k = 0;
      char last = 0;
      for (int64_t i = 0; i < s->len && k < 4; i++) {
        int c = toupper((unsigned char)s->s[i]);
        if (c < 'A' || c > 'Z') continue;
        char code = codes[c - 'A'];
        if (k == 0) {
          out[k++] = (char)c;
          last = code;
        } else if (code != last) {
          if (code != '0') out[k++] = code;
          last = code;
        }
      }
      set_pstr(r, k ? cstr(out) : cstr(""));
      return 1;
    }
    case B_CHUNK_SPLIT: {
      PStr *s = to_str(deref(&args[0]));
      int64_t len = nargs > 1 ? get_long(deref(&args[1])) : 76;
      PStr *end = nargs > 2 ? to_str(deref(&args[2])) : cstr("\r\n");
      if (len < 1) fatalf("ValueError", "chunk_split(): Argument #2 ($length) must be greater than 0");
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i += len) {
        buf_put(&b, s->s + i, i + len > s->len ? s->len - i : len);
        buf_put(&b, end->s, end->len);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_QUOTEMETA: {
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        if (strchr(".\\+*?[^]$()", s->s[i]) && s->s[i]) buf_put(&b, "\\", 1);
        buf_put(&b, &s->s[i], 1);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_FSYNC:
    case B_FDATASYNC: {
      PRes *s = stream_arg(&args[0], id == B_FSYNC ? "fsync" : "fdatasync");
      fflush(s->fp);
      set_bool(r, fsync(fileno(s->fp)) == 0);
      return 1;
    }
    case B_FNMATCH: {
      PStr *p = to_str(deref(&args[0])), *s = to_str(deref(&args[1]));
      int64_t fl = nargs > 2 ? get_long(deref(&args[2])) : 0;
      set_bool(r, fnmatch(p->s, s->s, (int)fl) == 0);
      return 1;
    }
    case B_CLASS_USES: {
      const PV *v = deref(&args[0]);
      PClass *c = v->tag == PHP_OBJECT ? obj(v)->cls : load_class(to_str(v)->s, to_str(v)->len);
      if (!c) {
        warnf("class_uses(): Class %s does not exist and could not be loaded", to_str(v)->s);
        set_bool(r, 0);
        return 1;
      }
      /* from the class's Reflection array: its traits */
      PArr *a = new_arr(4);
      if (c->refl) {
        PV info = {0};
        if (phprt_unserialize(c->refl, (int64_t)strlen(c->refl), &info) && info.tag == PHP_ARRAY) {
          int64_t e = arr_find_cstr(arr(&info), "traits");
          if (e >= 0 && arr(&info)->vals[e].tag == PHP_ARRAY) {
            PArr *t = arr(&arr(&info)->vals[e]);
            for (int64_t k = 0; k < t->n; k++) {
              PStr *nm = to_str(&t->vals[k]);
              *arr_set_cstr(a, nm->s) = t->vals[k];
            }
          }
        }
      }
      set_parr(r, a);
      return 1;
    }
    case B_UTF8_ENCODE: {
      PStr *out = convert_enc(to_str(deref(&args[0])), 1, 0, 0, 0, 0);
      set_pstr(r, out);
      return 1;
    }
    case B_UTF8_DECODE: {
      PStr *out = convert_enc(to_str(deref(&args[0])), 0, 1, 0, 0, 1);
      set_pstr(r, out ? out : cstr(""));
      return 1;
    }
    /* ---- mb_* (UTF-8) */
    case B_MB_STRWIDTH: {
      int64_t n;
      long *cps = utf8_points(to_str(deref(&args[0])), &n);
      int64_t w = 0;
      for (int64_t i = 0; i < n; i++) w += cp_width(cps[i]);
      free(cps);
      set_long(r, w);
      return 1;
    }
    case B_MB_STRIMWIDTH: {
      int64_t n;
      long *cps = utf8_points(to_str(deref(&args[0])), &n);
      int64_t start = get_long(deref(&args[1])), width = get_long(deref(&args[2]));
      PStr *marker = nargs > 3 ? to_str(deref(&args[3])) : cstr("");
      if (start < 0) start += n;
      if (start < 0) start = 0;
      if (start > n) start = n;
      int64_t total = 0;
      for (int64_t i = start; i < n; i++) total += cp_width(cps[i]);
      if (width < 0) width += total;
      if (total <= width) {
        set_pstr(r, utf8_of_points(cps + start, n - start));
        free(cps);
        return 1;
      }
      int64_t mn;
      long *mcps = utf8_points(marker, &mn);
      int64_t mw = 0;
      for (int64_t i = 0; i < mn; i++) mw += cp_width(mcps[i]);
      int64_t w = 0, end = start;
      while (end < n && w + cp_width(cps[end]) <= width - mw) w += cp_width(cps[end++]);
      PStr *head = utf8_of_points(cps + start, end - start);
      Buf b = {0};
      buf_put(&b, head->s, head->len);
      buf_put(&b, marker->s, marker->len);
      set_pstr(r, buf_str(&b));
      free(cps);
      free(mcps);
      return 1;
    }
    case B_MB_CONVERT_CASE: {
      PStr *s = to_str(deref(&args[0]));
      int64_t mode = get_long(deref(&args[1]));
      int64_t n;
      long *cps = utf8_points(s, &n);
      int word = 0;
      for (int64_t i = 0; i < n; i++) {
        int m = (int)(mode % 4);  /* 0 upper, 1 lower, 2 title, 3 fold (lower) */
        int letter = (cps[i] < 128 ? isalnum((int)cps[i]) : 1) || cps[i] == '\'';
        if (m == 0) cps[i] = (long)case_map((unsigned)cps[i], 1);
        else if (m == 1 || m == 3) cps[i] = (long)case_map((unsigned)cps[i], 0);
        else {
          cps[i] = (long)case_map((unsigned)cps[i], !word);
          word = letter;
        }
      }
      set_pstr(r, utf8_of_points(cps, n));
      free(cps);
      return 1;
    }
    case B_MB_STRRPOS:
    case B_MB_STRIPOS:
    case B_MB_STRRIPOS: {
      PStr *h = to_str(deref(&args[0])), *nd = to_str(deref(&args[1]));
      int64_t off = nargs > 2 ? get_long(deref(&args[2])) : 0;
      int ci = id != B_MB_STRRPOS;
      int64_t hn, nn;
      long *hc = utf8_points(h, &hn), *nc = utf8_points(nd, &nn);
      if (ci) {
        for (int64_t i = 0; i < hn; i++) hc[i] = (long)case_map((unsigned)hc[i], 0);
        for (int64_t i = 0; i < nn; i++) nc[i] = (long)case_map((unsigned)nc[i], 0);
      }
      int64_t from = off < 0 ? hn + off : off;
      if (from < 0 || from > hn) {
        free(hc);
        free(nc);
        fatalf("ValueError", "%s(): Argument #3 ($offset) must be contained in argument #1 ($haystack)",
               id == B_MB_STRRPOS ? "mb_strrpos" : id == B_MB_STRIPOS ? "mb_stripos" : "mb_strripos");
      }
      int64_t found = -1;
      int rev = id != B_MB_STRIPOS;
      for (int64_t i = rev ? hn - nn : (off < 0 ? from : from); rev ? i >= 0 : i + nn <= hn; i += rev ? -1 : 1) {
        if (rev && off >= 0 && i < from) break;
        if (rev && off < 0 && i + nn > hn + off + nn) continue;
        int64_t k = 0;
        while (k < nn && hc[i + k] == nc[k]) k++;
        if (k == nn) {
          found = i;
          break;
        }
      }
      free(hc);
      free(nc);
      if (found < 0) set_bool(r, 0);
      else set_long(r, found);
      return 1;
    }
    case B_MB_STR_PAD: {
      PStr *s = to_str(deref(&args[0]));
      int64_t len = get_long(deref(&args[1]));
      PStr *pad = nargs > 2 ? to_str(deref(&args[2])) : cstr(" ");
      int64_t type = nargs > 3 ? get_long(deref(&args[3])) : 1;
      int64_t sn, pn;
      long *sc = utf8_points(s, &sn), *pc = utf8_points(pad, &pn);
      if (pn == 0) fatalf("ValueError", "mb_str_pad(): Argument #3 ($pad_string) must be a non-empty string");
      int64_t total = len - sn;
      if (total <= 0) {
        set_pstr(r, s);
        return 1;
      }
      int64_t left = type == 0 ? total : type == 2 ? total / 2 : 0, right = total - left;
      long *o = xalloc(sizeof(long) * (size_t)(len + 1));
      int64_t k = 0;
      for (int64_t i = 0; i < left; i++) o[k++] = pc[i % pn];
      for (int64_t i = 0; i < sn; i++) o[k++] = sc[i];
      for (int64_t i = 0; i < right; i++) o[k++] = pc[i % pn];
      set_pstr(r, utf8_of_points(o, k));
      free(o);
      free(sc);
      free(pc);
      return 1;
    }
    case B_MB_SUBSTR_COUNT: {
      PStr *h = to_str(deref(&args[0])), *nd = to_str(deref(&args[1]));
      if (!nd->len) fatalf("ValueError", "mb_substr_count(): Argument #2 ($needle) must not be empty");
      int64_t c = 0;
      for (int64_t i = 0; i + nd->len <= h->len;) {
        if (!memcmp(h->s + i, nd->s, (size_t)nd->len)) {
          c++;
          i += nd->len;
        } else {
          i++;
        }
      }
      set_long(r, c);
      return 1;
    }
    case B_MB_STRCUT: {
      PStr *s = to_str(deref(&args[0]));
      int64_t start = get_long(deref(&args[1]));
      int64_t len = nargs > 2 && deref(&args[2])->tag != PHP_NULL ? get_long(deref(&args[2])) : s->len;
      if (start < 0) start += s->len;
      if (start < 0) start = 0;
      if (start > s->len) start = s->len;
      while (start > 0 && ((unsigned char)s->s[start] & 0xC0) == 0x80) start--;
      if (len < 0) len += s->len - start;
      int64_t end = start + len > s->len ? s->len : start + len;
      if (end < start) end = start;
      while (end < s->len && end > start && ((unsigned char)s->s[end] & 0xC0) == 0x80) end--;
      set_pstr(r, new_str(s->s + start, end - start));
      return 1;
    }
    case B_MB_CONVERT_ENCODING: {
      const PV *v = deref(&args[0]);
      PStr *to = to_str(deref(&args[1]));
      int ig, tr;
      int t = enc_of(to->s, &ig, &tr), f = 0;
      if (nargs > 2 && deref(&args[2])->tag != PHP_NULL) {
        const PV *fv = deref(&args[2]);
        PStr *fs = fv->tag == PHP_ARRAY ? (arr(fv)->n ? to_str(deref(&arr(fv)->vals[0])) : cstr("UTF-8")) : to_str(fv);
        char first[64];
        snprintf(first, sizeof first, "%s", fs->s);
        char *comma = strchr(first, ',');
        if (comma) *comma = 0;
        f = enc_of(first, &ig, &tr);
      }
      if (t < 0 || f < 0) {
        fatalf("ValueError", "mb_convert_encoding(): Argument #%d ($%s) must be a valid encoding, \"%s\" given", t < 0 ? 2 : 3,
               t < 0 ? "to_encoding" : "from_encoding", t < 0 ? to->s : to_str(deref(&args[2]))->s);
      }
      if (v->tag == PHP_ARRAY) {
        PArr *a = arr(v), *o = new_arr(a->n + 1);
        for (int64_t e = 0; e < a->n; e++) {
          if (a->vals[e].tag == PHP_UNDEF) continue;
          PStr *x = convert_enc(to_str(deref(&a->vals[e])), f == 3 ? 1 : f, t == 3 ? 1 : t, 0, 0, 1);
          set_pstr(arr_lookup_w(o, &a->keys[e]), x);
        }
        set_parr(r, o);
        return 1;
      }
      set_pstr(r, convert_enc(to_str(v), f == 3 ? 1 : f, t == 3 ? 1 : t, 0, 0, 1));
      return 1;
    }
    case B_MB_DETECT_ENCODING: {
      PStr *s = to_str(deref(&args[0]));
      int ascii = 1;
      for (int64_t i = 0; i < s->len; i++) if ((unsigned char)s->s[i] > 0x7F) ascii = 0;
      int strict = nargs > 2 && phprt_truthy(&args[2]);
      /* the first of the candidates (default ASCII, UTF-8) the string is valid in */
      const char *cands[16];
      int nc = 0;
      PArr *list = NULL;
      if (nargs > 1 && deref(&args[1])->tag != PHP_NULL) {
        const PV *lv = deref(&args[1]);
        if (lv->tag == PHP_ARRAY) list = arr(lv);
        else {
          static char tmp[256];
          snprintf(tmp, sizeof tmp, "%s", to_str(lv)->s);
          for (char *tok = strtok(tmp, ", "); tok && nc < 16; tok = strtok(NULL, ", ")) cands[nc++] = tok;
        }
      }
      if (list)
        for (int64_t e = 0; e < list->n && nc < 16; e++) cands[nc++] = to_str(deref(&list->vals[e]))->s;
      if (!nc && !list) { cands[nc++] = "ASCII"; cands[nc++] = "UTF-8"; }
      for (int i = 0; i < nc; i++) {
        int ig, tr;
        int e = enc_of(cands[i], &ig, &tr);
        if ((e == 2 && ascii) || (e == 0 && valid_utf8(s)) || e == 1 || e == 3) {
          static const char *names[] = {"UTF-8", "ISO-8859-1", "ASCII", "Windows-1252"};
          set_pstr(r, cstr(names[e]));
          return 1;
        }
      }
      (void)strict;
      set_bool(r, 0);
      return 1;
    }
    case B_MB_LIST_ENCODINGS: {
      PArr *a = new_arr(4);
      static const char *names[] = {"BASE64", "UUENCODE", "HTML-ENTITIES", "Quoted-Printable", "7bit", "8bit", "UTF-8",
                                    "ASCII", "ISO-8859-1", "Windows-1252"};
      for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) set_pstr(arr_append(a), cstr(names[i]));
      set_parr(r, a);
      return 1;
    }
    case B_FORWARD_STATIC_CALL:
    case B_FORWARD_STATIC_CALL_ARRAY: {
      PCall c;
      phprt_resolve_callable(&c, &args[0]);
      if (id == B_FORWARD_STATIC_CALL) phprt_call(&c, r, args + 1, nargs - 1);
      else phprt_call_spread(&c, r, &args[1]);
      return 1;
    }
    case B_DEBUG_PRINT_BACKTRACE: set_null(r); return 1;
    case B_GETDATE: {
      int64_t ts = nargs > 0 && deref(&args[0])->tag != PHP_NULL ? get_long(deref(&args[0])) : (int64_t)time(NULL);
      struct tm tm;
      break_time(ts, 0, &tm);
      static const char *days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
      static const char *months[] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                     "September", "October", "November", "December"};
      PArr *a = new_arr(12);
      set_long(arr_set_cstr(a, "seconds"), tm.tm_sec);
      set_long(arr_set_cstr(a, "minutes"), tm.tm_min);
      set_long(arr_set_cstr(a, "hours"), tm.tm_hour);
      set_long(arr_set_cstr(a, "mday"), tm.tm_mday);
      set_long(arr_set_cstr(a, "wday"), tm.tm_wday);
      set_long(arr_set_cstr(a, "mon"), tm.tm_mon + 1);
      set_long(arr_set_cstr(a, "year"), tm.tm_year + 1900);
      set_long(arr_set_cstr(a, "yday"), tm.tm_yday);
      set_pstr(arr_set_cstr(a, "weekday"), cstr(days[tm.tm_wday]));
      set_pstr(arr_set_cstr(a, "month"), cstr(months[tm.tm_mon]));
      PV z = {0};
      set_long(&z, 0);
      set_long(arr_lookup_w(a, &z), ts);
      set_parr(r, a);
      return 1;
    }
    case B_IDATE: {
      PStr *f = to_str(deref(&args[0]));
      int64_t ts = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? get_long(deref(&args[1])) : (int64_t)time(NULL);
      if (f->len != 1) fatalf("ValueError", "idate(): Argument #1 ($format) must be one character");
      PStr *s = format_date(f, ts, 0);
      set_long(r, strtoll(s->s, NULL, 10));
      return 1;
    }
    case B_PHPRT_FIBER: phprt_fiber_builtin(r, args, nargs); return 1;
    case B_PHPRT_CURL: return curl_builtin(r, args, nargs);
    case B_PHPRT_GD: return gd_builtin(r, args, nargs);
    case B_PHPRT_FILEINFO: return fileinfo_builtin(r, args, nargs);
    case B_PHPRT_MYSQLI: return mysqli_builtin(r, args, nargs);
    case B_PHPRT_PDO: return pdo_builtin(r, args, nargs);
    case B_PHPRT_SQLITE: return sqlite_builtin(r, args, nargs);
    case B_PHPRT_REF_ID: {
      /* ReflectionReference::fromArrayElement: the reference's address as a string, null for a plain value, false
       * when the key is not there */
      const PV *a = deref(&args[0]);
      PV k = norm_key(deref(&args[1]));
      int64_t e = a->tag == PHP_ARRAY ? arr_find(arr(a), &k) : -1;
      if (e < 0) set_bool(r, 0);
      else if (arr(a)->vals[e].tag != PHP_REFERENCE) set_null(r);
      else {
        char t[32];
        snprintf(t, sizeof t, "%p", (void *)ref_of(&arr(a)->vals[e]));
        set_pstr(r, cstr(t));
      }
      return 1;
    }
    default: return 0;  /* the next dispatcher of builtin_chain (phprt.c) */
  }
}
