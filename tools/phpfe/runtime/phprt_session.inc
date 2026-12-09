/* PHP's sessions (ext/session) with its default "files" handler and "php" serializer: session_start() reads
 * SAVE_PATH/sess_ID (session.save_path, "" the system's temporary directory) into $_SESSION and holds an exclusive
 * flock on the file until the session is written (session_write_close() or the end of the program), so the requests of
 * `prog --serve`, each its own process, see one another's sessions as php's do. The id comes from the session cookie
 * (session.name, PHPSESSID) or is made (32 hex digits); under --serve a new id is sent as a cookie, with the
 * cache limiter's headers. The settings are the session.* ini values (phprt_builtins_sys.inc).
 * Not done: session_set_save_handler, garbage collection of old files (session_gc() deletes nothing), use_strict_mode,
 * ids in URLs. Included by phprt.c after phprt_http.inc. */

#include <fcntl.h>
#include <sys/file.h>

static int sess_active;      /* PHP_SESSION_ACTIVE */
static int sess_vars;        /* $_SESSION is the session's (from session_start to session_destroy) */
static PStr *sess_id;        /* the id ("" none) */
static int sess_fd = -1;     /* the open, locked file of the active session */
static PStr *sess_path_used; /* its path */

static const char *sess_ini(const char *k) {
  if (ini) {
    int64_t e = arr_find_cstr(ini, k);
    if (e >= 0) return to_str(&ini->vals[e])->s;
  }
  const char *d = ini_default(k);
  return d ? d : "";
}
static void sess_ini_set(const char *k, PStr *v) {
  if (!ini) ini = new_arr(8);
  PV s = {0};
  set_pstr(&s, v);
  *arr_set_cstr(ini, k) = s;
}
static int sess_ini_bool(const char *k) {
  const char *v = sess_ini(k);
  return !strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "true") || !strcasecmp(v, "yes");
}
static PStr *sess_current_id(void) { return sess_id ? sess_id : cstr(""); }

/* an id of session.sid_length characters, session.sid_bits_per_character bits each (4: 0-9a-f, 5: 0-9a-v, 6: also
   A-Z , and -) */
static PStr *sess_make_id(PStr *prefix) {
  static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ,-";
  int64_t len = strtoll(sess_ini("session.sid_length"), NULL, 10);
  int bits = (int)strtol(sess_ini("session.sid_bits_per_character"), NULL, 10);
  if (len < 22 || len > 256) len = 32;
  if (bits < 4 || bits > 6) bits = 4;
  unsigned char rnd[256];
  FILE *f = fopen("/dev/urandom", "rb");
  if (!f || fread(rnd, 1, (size_t)len, f) != (size_t)len)
    for (int64_t i = 0; i < len; i++) rnd[i] = (unsigned char)rand();
  if (f) fclose(f);
  Buf b = {0};
  if (prefix) buf_put(&b, prefix->s, prefix->len);
  for (int64_t i = 0; i < len; i++) buf_put(&b, &digits[rnd[i] & ((1 << bits) - 1)], 1);
  return buf_str(&b);
}

static int sess_valid_id(const PStr *s) {
  if (s->len == 0 || s->len > 256) return 0;
  for (int64_t i = 0; i < s->len; i++) {
    char c = s->s[i];
    if (!isalnum((unsigned char)c) && c != ',' && c != '-') return 0;
  }
  return 1;
}

static PStr *sess_file(PStr *id) {
  const char *sp = sess_ini("session.save_path");
  const char *semi = strrchr(sp, ';'); /* "N;MODE;/path": the directory is last */
  if (semi) sp = semi + 1;
  Buf b = {0};
  if (*sp) {
    buf_puts(&b, sp);
  } else {
    const char *t = getenv("TMPDIR");
    buf_puts(&b, t && *t ? t : "/tmp");
  }
  while (b.n > 1 && b.p[b.n - 1] == '/') b.n--;
  buf_puts(&b, "/sess_");
  buf_put(&b, id->s, id->len);
  return buf_str(&b);
}

static PV *sess_global(void) { return W(phprt_global_slot("_SESSION")); }

/* the "php" serializer: KEY|serialize(VALUE) for each string key */
static int sess_decode_into(PArr *a, const char *p, const char *end) {
  while (p < end) {
    const char *bar = memchr(p, '|', (size_t)(end - p));
    if (!bar) return 0;
    PV k = {0}, v = {0};
    set_pstr(&k, new_str(p, (int64_t)(bar - p)));
    Unser u = {bar + 1, bar + 1, end, 0};
    set_null(&v);
    if (!unser(&u, &v)) return 0;
    *arr_lookup_w(a, &k) = v;
    p = u.p;
  }
  return 1;
}

static PStr *sess_encode(int warn_missing) {
  if (!sess_vars) {
    if (warn_missing) warnf("session_encode(): Cannot encode non-existent session");
    return NULL;
  }
  const PV *g = deref(sess_global());
  Buf b = {0};
  buf_put(&b, "", 0);
  if (g->tag != PHP_ARRAY) return buf_str(&b);
  PArr *a = arr(g);
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    if (a->keys[e].tag != PHP_STRING) {
      warnf("session_encode(): Skipping numeric key %lld", (long long)a->keys[e].v);
      continue;
    }
    PStr *k = str(&a->keys[e]);
    if (memchr(k->s, '|', (size_t)k->len)) return NULL;
    buf_put(&b, k->s, k->len);
    buf_puts(&b, "|");
    ser(&b, &a->vals[e], 0);
  }
  return buf_str(&b);
}

static void sess_set_vars(PArr *a) {
  PV v = {0};
  set_parr(&v, a);
  phprt_assign(phprt_global_slot("_SESSION"), &v);
  phprt_release(&v);
  sess_vars = 1;
}

/* read the open file into a new $_SESSION */
static void sess_read(void) {
  PArr *a = new_arr(4);
  Buf b = {0};
  char chunk[8192];
  ssize_t n;
  lseek(sess_fd, 0, SEEK_SET);
  while ((n = read(sess_fd, chunk, sizeof chunk)) > 0) buf_put(&b, chunk, n);
  if (b.n && !sess_decode_into(a, b.p, b.p + b.n)) {
    a = new_arr(4);
    warnf("session_start(): Failed to decode session object. Session has been destroyed");
  }
  free(b.p);
  sess_set_vars(a);
}

static int sess_open(PStr *id) {
  PStr *path = sess_file(id);
  int fd = open(phprt_fs(path->s), O_CREAT | O_RDWR, 0600);
  if (fd < 0) {
    warnf("session_start(): open(%s, O_RDWR) failed: %s (%d)", path->s, strerror(errno), errno);
    return 0;
  }
  flock(fd, LOCK_EX);
  sess_fd = fd;
  sess_path_used = path;
  return 1;
}

static void sess_close(void) {
  if (sess_fd >= 0) close(sess_fd); /* the lock goes with it */
  sess_fd = -1;
  sess_active = 0;
}

static int sess_write(void) {
  PStr *d = sess_encode(0);
  int ok = 1;
  if (d && sess_fd >= 0) {
    if (ftruncate(sess_fd, 0) != 0 || pwrite(sess_fd, d->s, (size_t)d->len, 0) != (ssize_t)d->len) ok = 0;
  } else {
    ok = 0;
  }
  if (!ok)
    warnf("session_write_close(): Failed to write session data using user defined save handler. "
          "(session.save_path: %s, handler: files)", sess_ini("session.save_path"));
  sess_close();
  return ok;
}

/* the session cookie (replacing one sent before) and, at the start, the cache limiter's headers: --serve only */
static void sess_send_cookie(void) {
  if (!phprt_http_mode || !sess_ini_bool("session.use_cookies")) return;
  const char *name = sess_ini("session.name");
  size_t nl = strlen(name);
  int j = 0;
  for (int i = 0; i < nhttp_hdrs; i++) {
    const char *h = http_hdrs[i];
    if (hdr_name_is(h, "Set-Cookie", 10)) {
      const char *v = h + 11;
      while (*v == ' ') v++;
      if (!strncmp(v, name, nl) && v[nl] == '=') {
        free(http_hdrs[i]);
        continue;
      }
    }
    http_hdrs[j++] = http_hdrs[i];
  }
  nhttp_hdrs = j;
  Buf b = {0};
  char d[64];
  buf_puts(&b, "Set-Cookie: ");
  buf_puts(&b, name);
  buf_puts(&b, "=");
  PStr *ev = url_encode(sess_current_id(), 1);
  buf_put(&b, ev->s, ev->len);
  int64_t life = strtoll(sess_ini("session.cookie_lifetime"), NULL, 10);
  if (life > 0) {
    int64_t t = (int64_t)time(NULL) + life;
    buf_puts(&b, "; expires=");
    buf_puts(&b, cookie_date(t, d, sizeof d));
    snprintf(d, sizeof d, "; Max-Age=%lld", (long long)life);
    buf_puts(&b, d);
  }
  const char *path = sess_ini("session.cookie_path"), *domain = sess_ini("session.cookie_domain");
  const char *samesite = sess_ini("session.cookie_samesite");
  if (*path) {
    buf_puts(&b, "; path=");
    buf_puts(&b, path);
  }
  if (*domain) {
    buf_puts(&b, "; domain=");
    buf_puts(&b, domain);
  }
  if (sess_ini_bool("session.cookie_secure")) buf_puts(&b, "; secure");
  if (sess_ini_bool("session.cookie_httponly")) buf_puts(&b, "; HttpOnly");
  if (*samesite) {
    buf_puts(&b, "; SameSite=");
    buf_puts(&b, samesite);
  }
  hdr_add(b.p, (size_t)b.n);
  free(b.p);
}

static void sess_cache_headers(void) {
  if (!phprt_http_mode) return;
  const char *lim = sess_ini("session.cache_limiter");
  static const char *nocache[] = {"Expires: Thu, 19 Nov 1981 08:52:00 GMT",
                                  "Cache-Control: no-store, no-cache, must-revalidate", "Pragma: no-cache"};
  char line[128];
  int64_t exp = strtoll(sess_ini("session.cache_expire"), NULL, 10) * 60;
  if (!strcmp(lim, "nocache")) {
    for (int i = 0; i < 3; i++) hdr_add(nocache[i], strlen(nocache[i]));
  } else if (!strcmp(lim, "public") || !strcmp(lim, "private") || !strcmp(lim, "private_no_expire")) {
    if (!strcmp(lim, "public")) {
      char d[64];
      snprintf(line, sizeof line, "Expires: %s", cookie_date((int64_t)time(NULL) + exp, d, sizeof d));
      hdr_add(line, strlen(line));
    } else if (!strcmp(lim, "private")) {
      hdr_add(nocache[0], strlen(nocache[0]));
    }
    snprintf(line, sizeof line, "Cache-Control: %s, max-age=%lld", !strcmp(lim, "public") ? "public" : "private",
             (long long)exp);
    hdr_add(line, strlen(line));
  }
}

/* session_start's OPTIONS: session.* settings, read_and_close apart */
static int sess_start(PV *opts) {
  int read_and_close = 0;
  if (opts) {
    const PV *o = deref(opts);
    if (o->tag != PHP_ARRAY)
      fatalf("TypeError", "session_start(): Argument #1 ($options) must be of type array, %s given", type_name(o));
    PArr *a = arr(o);
    for (int64_t e = 0; e < a->n; e++) {
      if (a->vals[e].tag == PHP_UNDEF || a->keys[e].tag != PHP_STRING) continue;
      PStr *k = str(&a->keys[e]);
      const PV *v = deref(&a->vals[e]);
      if (!strcmp(k->s, "read_and_close")) {
        read_and_close = phprt_truthy(v);
        continue;
      }
      Buf b = {0};
      buf_puts(&b, "session.");
      buf_put(&b, k->s, k->len);
      buf_put(&b, "", 0);
      PV s = {0};
      if (v->tag == PHP_TRUE || v->tag == PHP_FALSE) set_pstr(&s, cstr(v->tag == PHP_TRUE ? "1" : "0"));
      else set_pstr(&s, to_str(v));
      sess_ini_set(b.p, str(&s));
      free(b.p);
    }
  }
  if (sess_active) {
    noticef("session_start(): Ignoring session_start() because a session is already active");
    return 1;
  }
  if (phprt_output_started) {
    warnf("session_start(): Session cannot be started after headers have already been sent");
    return 0;
  }
  int send = 0;
  if (!sess_id || sess_id->len == 0) {
    sess_id = NULL;
    if (sess_ini_bool("session.use_cookies")) {
      const PV *c = deref(phprt_global_slot("_COOKIE"));
      if (c->tag == PHP_ARRAY) {
        int64_t e = arr_find_cstr(arr(c), sess_ini("session.name"));
        if (e >= 0 && deref(&arr(c)->vals[e])->tag == PHP_STRING) sess_id = to_str(deref(&arr(c)->vals[e]));
      }
    }
    if (!sess_id) {
      sess_id = sess_make_id(NULL);
      send = 1;
    }
  } else {
    send = 1; /* an id set by session_id(): sent as php does */
  }
  if (!sess_valid_id(sess_id)) {
    warnf("session_start(): Session ID is too long or contains illegal characters. Only the A-Z, a-z, 0-9, \"-\", "
          "and \",\" characters are allowed");
    sess_id = NULL;
    return 0;
  }
  if (!sess_open(sess_id)) return 0;
  sess_active = 1;
  sess_read();
  if (send) sess_send_cookie();
  sess_cache_headers();
  if (read_and_close) sess_close();
  return 1;
}

/* the end of the program: the active session is written (php's request shutdown) */
void phprt_session_shutdown(void) {
  if (sess_active) sess_write();
}

static int session_builtin(int id, PV *r, PV *args, int nargs) {
  const PV *a0 = nargs > 0 ? deref(&args[0]) : NULL;
  int given = a0 && a0->tag != PHP_NULL;
  switch (id) {
    case B_SESSION_STATUS: set_long(r, sess_active ? 2 : 1); return 1;
    case B_SESSION_START: set_bool(r, sess_start(nargs > 0 ? &args[0] : NULL)); return 1;
    case B_SESSION_ID: {
      PStr *old = sess_current_id();
      if (given) {
        if (sess_active) {
          warnf("session_id(): Session ID cannot be changed when a session is active");
          set_bool(r, 0);
          return 1;
        }
        if (phprt_output_started) {
          warnf("session_id(): Session ID cannot be changed after headers have already been sent");
          set_bool(r, 0);
          return 1;
        }
        sess_id = to_str(a0);
      }
      set_pstr(r, old);
      return 1;
    }
    case B_SESSION_NAME: {
      PStr *old = cstr(sess_ini("session.name"));
      if (given) {
        if (sess_active) {
          warnf("session_name(): Session name cannot be changed when a session is active");
          set_bool(r, 0);
          return 1;
        }
        sess_ini_set("session.name", to_str(a0));
      }
      set_pstr(r, old);
      return 1;
    }
    case B_SESSION_WRITE_CLOSE:
    case B_SESSION_COMMIT:
      set_bool(r, sess_active ? sess_write() : 0);
      return 1;
    case B_SESSION_ABORT:
      if (!sess_active) {
        set_bool(r, 0);
        return 1;
      }
      sess_close();
      set_bool(r, 1);
      return 1;
    case B_SESSION_RESET:
      if (!sess_active) {
        set_bool(r, 0);
        return 1;
      }
      sess_read();
      set_bool(r, 1);
      return 1;
    case B_SESSION_UNSET:
      if (!sess_active) {
        set_bool(r, 0);
        return 1;
      }
      sess_set_vars(new_arr(0));
      set_bool(r, 1);
      return 1;
    case B_SESSION_DESTROY:
      if (!sess_active) {
        warnf("session_destroy(): Trying to destroy uninitialized session");
        set_bool(r, 0);
        return 1;
      }
      unlink(phprt_fs(sess_path_used->s));
      sess_close();
      sess_vars = 0;
      sess_id = NULL;
      set_bool(r, 1);
      return 1;
    case B_SESSION_REGENERATE_ID: {
      if (!sess_active) {
        warnf("session_regenerate_id(): Session ID cannot be regenerated when there is no active session");
        set_bool(r, 0);
        return 1;
      }
      if (phprt_output_started) {
        warnf("session_regenerate_id(): Session ID cannot be regenerated after headers have already been sent");
        set_bool(r, 0);
        return 1;
      }
      /* the old session: deleted, or written with the data as it is; the data goes on under the new id */
      if (given && phprt_truthy(a0)) {
        unlink(phprt_fs(sess_path_used->s));
        sess_close();
      } else {
        sess_write();
      }
      sess_id = sess_make_id(NULL);
      if (!sess_open(sess_id)) {
        set_bool(r, 0);
        return 1;
      }
      sess_active = 1;
      sess_send_cookie();
      set_bool(r, 1);
      return 1;
    }
    case B_SESSION_CREATE_ID: set_pstr(r, sess_make_id(nargs > 0 ? to_str(a0) : NULL)); return 1;
    case B_SESSION_ENCODE: {
      PStr *s = sess_encode(1);
      if (s) set_pstr(r, s);
      else set_bool(r, 0);
      return 1;
    }
    case B_SESSION_DECODE: {
      if (!sess_active) {
        warnf("session_decode(): Session data cannot be decoded when there is no active session");
        set_bool(r, 0);
        return 1;
      }
      PStr *s = to_str(a0);
      PV *g = sess_global();
      if (deref(g)->tag != PHP_ARRAY) sess_set_vars(new_arr(4));
      PArr *a = separate(W(sess_global()));
      set_bool(r, sess_decode_into(a, s->s, s->s + s->len));
      return 1;
    }
    case B_SESSION_GET_COOKIE_PARAMS: {
      PArr *a = new_arr(6);
      set_long(arr_set_cstr(a, "lifetime"), strtoll(sess_ini("session.cookie_lifetime"), NULL, 10));
      set_pstr(arr_set_cstr(a, "path"), cstr(sess_ini("session.cookie_path")));
      set_pstr(arr_set_cstr(a, "domain"), cstr(sess_ini("session.cookie_domain")));
      set_bool(arr_set_cstr(a, "secure"), sess_ini_bool("session.cookie_secure"));
      set_bool(arr_set_cstr(a, "httponly"), sess_ini_bool("session.cookie_httponly"));
      set_pstr(arr_set_cstr(a, "samesite"), cstr(sess_ini("session.cookie_samesite")));
      set_parr(r, a);
      return 1;
    }
    case B_SESSION_SET_COOKIE_PARAMS: {
      if (sess_active) {
        warnf("session_set_cookie_params(): Session cookie parameters cannot be changed when a session is active");
        set_bool(r, 0);
        return 1;
      }
      static const char *keys[] = {"lifetime", "path", "domain", "secure", "httponly", "samesite"};
      if (a0->tag == PHP_ARRAY) {
        PArr *o = arr(a0);
        for (int64_t e = 0; e < o->n; e++) {
          if (o->vals[e].tag == PHP_UNDEF || o->keys[e].tag != PHP_STRING) continue;
          PStr *k = str(&o->keys[e]);
          int found = 0;
          for (int i = 0; i < 6 && !found; i++) found = !strcasecmp(k->s, keys[i]);
          if (!found) {
            warnf("session_set_cookie_params(): Argument #1 ($lifetime_or_options) contains an unrecognized key \"%s\"",
                  k->s);
            continue;
          }
          char name[64];
          snprintf(name, sizeof name, "session.cookie_%s", k->s);
          for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
          const PV *v = deref(&o->vals[e]);
          sess_ini_set(name, v->tag == PHP_TRUE ? cstr("1") : v->tag == PHP_FALSE ? cstr("0") : to_str(v));
        }
      } else {
        for (int i = 0; i < nargs && i < 5; i++) {
          const PV *v = deref(&args[i]);
          if (i > 0 && v->tag == PHP_NULL) continue;
          char name[64];
          snprintf(name, sizeof name, "session.cookie_%s", keys[i]);
          sess_ini_set(name, v->tag == PHP_TRUE ? cstr("1") : v->tag == PHP_FALSE ? cstr("0") : to_str(v));
        }
      }
      set_bool(r, 1);
      return 1;
    }
    case B_SESSION_SAVE_PATH:
    case B_SESSION_CACHE_LIMITER:
    case B_SESSION_MODULE_NAME: {
      const char *key = id == B_SESSION_SAVE_PATH ? "session.save_path"
                        : id == B_SESSION_CACHE_LIMITER ? "session.cache_limiter" : "session.save_handler";
      PStr *old = cstr(sess_ini(key));
      if (given) {
        if (sess_active) {
          warnf("%s(): Session %s cannot be changed when a session is active",
                id == B_SESSION_SAVE_PATH ? "session_save_path" : id == B_SESSION_CACHE_LIMITER ? "session_cache_limiter"
                                                                                               : "session_module_name",
                id == B_SESSION_SAVE_PATH ? "save path" : id == B_SESSION_CACHE_LIMITER ? "cache limiter" : "save handler module");
          set_bool(r, 0);
          return 1;
        }
        if (id == B_SESSION_MODULE_NAME && strcmp(to_str(a0)->s, "files")) {
          warnf("session_module_name(): Session handler module \"%s\" cannot be found", to_str(a0)->s);
          set_bool(r, 0);
          return 1;
        }
        sess_ini_set(key, to_str(a0));
      }
      set_pstr(r, old);
      return 1;
    }
    case B_SESSION_CACHE_EXPIRE: {
      int64_t old = strtoll(sess_ini("session.cache_expire"), NULL, 10);
      if (given) sess_ini_set("session.cache_expire", to_str(a0));
      set_long(r, old);
      return 1;
    }
    case B_SESSION_GC:
      if (!sess_active) {
        warnf("session_gc(): Session cannot be garbage collected when there is no active session");
        set_bool(r, 0);
        return 1;
      }
      set_long(r, 0);
      return 1;
    default: return 0;
  }
}
