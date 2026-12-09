/* The builtins of the system: files and paths, the environment, time, settings (phprt_builtin, after more_builtin). */
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static PStr *arg_path(PV *args, int i) { return to_str(deref(&args[i])); }

static void basename_of(PV *r, const PStr *p, const PStr *suffix) {
  int64_t end = p->len;
  while (end > 0 && p->s[end - 1] == '/') end--;
  int64_t start = end;
  while (start > 0 && p->s[start - 1] != '/') start--;
  int64_t n = end - start;
  if (suffix && suffix->len > 0 && suffix->len < n && memcmp(p->s + end - suffix->len, suffix->s, (size_t)suffix->len) == 0)
    n -= suffix->len;
  set_pstr(r, new_str(p->s + start, n));
}

/* zend_dirname: the length of PATH's directory part ("." and "/" are returned as such). */
static PStr *dirname_of(const char *s, int64_t len) {
  if (len == 0) return new_str("", 0);
  int64_t end = len - 1;
  while (end >= 0 && s[end] == '/') end--;
  if (end < 0) return new_str("/", 1);
  while (end >= 0 && s[end] != '/') end--;
  if (end < 0) return new_str(".", 1);
  while (end >= 0 && s[end] == '/') end--;
  if (end < 0) return new_str("/", 1);
  return new_str(s, end + 1);
}

static void stream_warn(const char *fn, const char *path) {
  warnf("%s(%s): Failed to open stream: %s", fn, path, strerror(errno));
}

static PArr *ini;  /* ini_set's values */

static const char *ini_default(const char *name) {
  static const char *defaults[][2] = {
      {"display_errors", ""}, {"error_reporting", "22527"}, {"memory_limit", "128M"}, {"precision", "14"},
      {"serialize_precision", "-1"}, {"date.timezone", "UTC"}, {"default_charset", "UTF-8"},
      {"max_execution_time", "0"}, {"log_errors", "1"}, {"html_errors", "0"}, {"zend.assertions", "-1"},
      {"output_buffering", "0"}, {"short_open_tag", "1"},
      {"highlight.comment", "#FF8000"}, {"highlight.default", "#0000BB"}, {"highlight.html", "#000000"},
      {"highlight.keyword", "#007700"}, {"highlight.string", "#DD0000"}, {"include_path", ".:/usr/share/php"},
      /* sessions (phprt_session.inc); session.save_path "" is the system's temporary directory */
      {"session.save_path", ""}, {"session.name", "PHPSESSID"}, {"session.use_cookies", "1"},
      {"session.use_only_cookies", "1"}, {"session.use_strict_mode", "0"}, {"session.cookie_lifetime", "0"},
      {"session.cookie_path", "/"}, {"session.cookie_domain", ""}, {"session.cookie_secure", "0"},
      {"session.cookie_httponly", "0"}, {"session.cookie_samesite", ""}, {"session.gc_maxlifetime", "1440"},
      {"session.cache_limiter", "nocache"}, {"session.cache_expire", "180"}, {"session.serialize_handler", "php"},
      {"session.save_handler", "files"}, {"session.auto_start", "0"}, {"session.sid_length", "32"},
      {"session.sid_bits_per_character", "4"}, {"session.lazy_write", "1"},
      {"sendmail_path", "/usr/sbin/sendmail -t -i"}, {"mail.add_x_header", "0"},
      {"upload_max_filesize", "2M"}, {"post_max_size", "8M"}, {"max_input_time", "-1"}, {"max_input_vars", "1000"},
      {"file_uploads", "1"}, {"max_file_uploads", "20"}, {"upload_tmp_dir", ""}, {"allow_url_fopen", "1"},
      {"user_agent", ""}, {"default_socket_timeout", "60"},
  };
  for (size_t i = 0; i < sizeof defaults / sizeof defaults[0]; i++)
    if (strcmp(defaults[i][0], name) == 0) return defaults[i][1];
  return NULL;
}

static int error_level = 22527; /* E_ALL & ~E_DEPRECATED & ~E_STRICT */

static const char *ini_value(const char *name) {
  int64_t e = ini ? arr_find_cstr(ini, name) : -1;
  if (e >= 0) return to_str(&ini->vals[e])->s;
  const char *d = ini_default(name);
  return d ? d : "";
}

static int ini_on(const char *name) {
  const char *v = ini_value(name);
  return atoi(v) || !strcasecmp(v, "on") || !strcasecmp(v, "yes") || !strcasecmp(v, "true");
}

static int sys_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_HIGHLIGHT_FILE:
    case B_SHOW_SOURCE:
    case B_HIGHLIGHT_STRING:
    case B_PHP_STRIP_WHITESPACE: {
      const char *fn = id == B_HIGHLIGHT_FILE   ? "highlight_file"
                       : id == B_SHOW_SOURCE    ? "show_source"
                       : id == B_HIGHLIGHT_STRING ? "highlight_string"
                                                : "php_strip_whitespace";
      PStr *src;
      int64_t skip = 0;
      if (id == B_HIGHLIGHT_STRING) {
        src = to_str(deref(&args[0]));
      } else {
        PStr *p = arg_path(args, 0);
        FILE *f = fopen(phprt_fs(p->s), "rb");
        struct stat st;
        if (f && fstat(fileno(f), &st) == 0 && S_ISDIR(st.st_mode)) {
          fclose(f);
          f = NULL;
          errno = EISDIR;
        }
        if (!f) {
          stream_warn(fn, p->s);
          if (id == B_PHP_STRIP_WHITESPACE) {
            set_pstr(r, new_str("", 0));
          } else {
            warnf("%s(): Failed opening '%s' for highlighting", fn, p->s);
            set_bool(r, 0);
          }
          return 1;
        }
        Buf b = {0};
        char chunk[65536];
        size_t k;
        while ((k = fread(chunk, 1, sizeof chunk, f)) > 0) buf_put(&b, chunk, (int64_t)k);
        fclose(f);
        src = buf_str(&b);
        skip = hl_shebang(src->s, src->len);
      }
      Buf o = {0};
      if (id == B_PHP_STRIP_WHITESPACE) {
        php_strip(&o, src->s + skip, src->len - skip, ini_on("short_open_tag"));
        set_pstr(r, buf_str(&o));
        return 1;
      }
      const char *colors[5] = {ini_value("highlight.html"), ini_value("highlight.comment"),
                               ini_value("highlight.default"), ini_value("highlight.string"),
                               ini_value("highlight.keyword")};
      php_highlight(&o, src->s + skip, src->len - skip, ini_on("short_open_tag"), colors);
      PStr *out = buf_str(&o);
      if (nargs > 1 && phprt_truthy(deref(&args[1]))) {
        set_pstr(r, out);
      } else {
        phprt_out(out->s, out->len);
        set_bool(r, 1);
      }
      return 1;
    }
    case B_BASENAME: basename_of(r, arg_path(args, 0), nargs > 1 ? arg_path(args, 1) : NULL); return 1;
    case B_DIRNAME: {
      PStr *p = arg_path(args, 0);
      int64_t levels = nargs > 1 ? get_long(deref(&args[1])) : 1;
      if (levels < 1) fatalf("ValueError", "dirname(): Argument #2 ($levels) must be greater than or equal to 1");
      PStr *d = p;
      for (int64_t i = 0; i < levels; i++) {
        PStr *n = dirname_of(d->s, d->len);
        int same = n->len == d->len && memcmp(n->s, d->s, (size_t)n->len) == 0;
        d = n;
        if (same) break;
      }
      set_pstr(r, d);
      return 1;
    }
    case B_FILE_EXISTS:
    case B_IS_FILE:
    case B_IS_DIR: {
      struct stat st;
      PStr *p = arg_path(args, 0);
      int ok = p->len > 0 && stat(phprt_fs(p->s), &st) == 0;
      if (ok && id == B_IS_FILE) ok = S_ISREG(st.st_mode);
      if (ok && id == B_IS_DIR) ok = S_ISDIR(st.st_mode);
      set_bool(r, ok);
      return 1;
    }
    case B_IS_READABLE: set_bool(r, access(phprt_fs(arg_path(args, 0)->s), R_OK) == 0); return 1;
    case B_IS_WRITABLE: set_bool(r, access(phprt_fs(arg_path(args, 0)->s), W_OK) == 0); return 1;
    case B_REALPATH: {
      char buf[PATH_MAX];
      PStr *p = arg_path(args, 0);
      if (realpath(phprt_fs(p->len ? p->s : "."), buf)) {
        phprt_fs_back(buf, sizeof buf);
        set_pstr(r, cstr(buf));
      }
      else set_bool(r, 0);
      return 1;
    }
    case B_FILE_GET_CONTENTS:
    case B_FILE: {
      const char *fn = id == B_FILE ? "file" : "file_get_contents";
      PStr *p = arg_path(args, 0);
      FILE *f = !strcasecmp(p->s, "php://input") ? php_input() : fopen(phprt_fs(p->s), "rb");
      struct stat st;
      if (!f || (fstat(fileno(f), &st) == 0 && S_ISDIR(st.st_mode))) {
        if (f) {
          fclose(f);
          warnf("%s(): Read of %d bytes failed with errno=21 Is a directory", fn, 8192);
          if (id == B_FILE_GET_CONTENTS) set_pstr(r, new_str("", 0));
          else set_parr(r, new_arr(1));
          return 1;
        }
        stream_warn(fn, p->s);
        set_bool(r, 0);
        return 1;
      }
      Buf b = {0};
      char chunk[65536];
      size_t n;
      while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) buf_put(&b, chunk, (int64_t)n);
      fclose(f);
      PStr *all = buf_str(&b);
      if (id == B_FILE_GET_CONTENTS) {
        int64_t off = nargs > 3 ? get_long(deref(&args[3])) : 0;
        if (off < 0) off += all->len;
        if (off < 0 || off > all->len) {
          warnf("file_get_contents(): Failed to seek to position %lld in the stream", (long long)off);
          set_bool(r, 0);
          return 1;
        }
        int64_t len = nargs > 4 && deref(&args[4])->tag != PHP_NULL ? get_long(deref(&args[4])) : all->len - off;
        if (len < 0) fatalf("ValueError", "file_get_contents(): Argument #5 ($length) must be greater than or equal to 0");
        if (off + len > all->len) len = all->len - off;
        set_pstr(r, off == 0 && len == all->len ? all : new_str(all->s + off, len));
        return 1;
      }
      int64_t flags = nargs > 1 ? get_long(deref(&args[1])) : 0;
      PArr *a = new_arr(16);
      int64_t i = 0;
      while (i < all->len) {
        int64_t j = i;
        while (j < all->len && all->s[j] != '\n') j++;
        int64_t len = j - i + (j < all->len ? 1 : 0);
        if (flags & 2) {  /* FILE_IGNORE_NEW_LINES */
          len = j - i;
          if (len > 0 && all->s[i + len - 1] == '\r') len--;
        }
        if (!((flags & 4) && (flags & 2) && len == 0)) set_pstr(arr_append(a), new_str(all->s + i, len));
        i = j + 1;
      }
      set_parr(r, a);
      return 1;
    }
    case B_FILE_PUT_CONTENTS: {
      PStr *p = arg_path(args, 0);
      int64_t flags = nargs > 2 ? get_long(deref(&args[2])) : 0;
      const PV *d = deref(&args[1]);
      PStr *data;
      if (d->tag == PHP_ARRAY) {
        Buf b = {0};
        PArr *a = arr(d);
        for (int64_t e = 0; e < a->n; e++) {
          if (a->vals[e].tag == PHP_UNDEF) continue;
          PStr *s = to_str(deref(&a->vals[e]));
          buf_put(&b, s->s, s->len);
        }
        data = buf_str(&b);
      } else {
        data = to_str(d);
      }
      FILE *f = fopen(phprt_fs(p->s), (flags & 8) ? "ab" : "wb");
      if (!f) {
        stream_warn("file_put_contents", p->s);
        set_bool(r, 0);
        return 1;
      }
      fwrite(data->s, 1, (size_t)data->len, f);
      fclose(f);
      set_long(r, data->len);
      return 1;
    }
    case B_UNLINK:
    case B_RMDIR: {
      PStr *p = arg_path(args, 0);
      int ok = (id == B_UNLINK ? unlink(phprt_fs(p->s)) : rmdir(phprt_fs(p->s))) == 0;
      if (!ok) warnf("%s(%s): %s", id == B_UNLINK ? "unlink" : "rmdir", p->s, strerror(errno));
      set_bool(r, ok);
      return 1;
    }
    case B_MKDIR: {
      PStr *p = arg_path(args, 0);
      int mode = nargs > 1 ? (int)get_long(deref(&args[1])) : 0777;
      int rec = nargs > 2 && phprt_truthy(&args[2]);
      int ok;
      if (rec) {
        char *t = xalloc((size_t)p->len + 1);
        memcpy(t, p->s, (size_t)p->len + 1);
        ok = 1;
        for (char *s = t + 1; *s && ok; s++)
          if (*s == '/') {
            *s = 0;
            if (mkdir(phprt_fs(t), (mode_t)mode) != 0 && errno != EEXIST) ok = 0;
            *s = '/';
          }
        if (ok) ok = mkdir(phprt_fs(t), (mode_t)mode) == 0;
      } else {
        ok = mkdir(phprt_fs(p->s), (mode_t)mode) == 0;
      }
      if (!ok) warnf("mkdir(): %s", strerror(errno));
      set_bool(r, ok);
      return 1;
    }
    case B_SCANDIR: {
      PStr *p = arg_path(args, 0);
      DIR *d = opendir(phprt_fs(p->s));
      if (!d) {
        warnf("scandir(%s): Failed to open directory: %s", p->s, strerror(errno));
        warnf("scandir(): (errno %d): %s", errno, strerror(errno));
        set_bool(r, 0);
        return 1;
      }
      PArr *a = new_arr(16);
      struct dirent *de;
      while ((de = readdir(d))) set_pstr(arr_append(a), cstr(de->d_name));
      closedir(d);
      set_parr(r, a);
      PV fn = {0};
      set_pstr(&fn, cstr(nargs > 1 && get_long(deref(&args[1])) == 1 ? "rsort" : "sort"));
      PCall c;
      phprt_resolve_callable(&c, &fn);
      PV ref = {0}, res = {0};
      memset(&ref, 0, sizeof ref);
      phprt_make_ref(&ref, r);
      phprt_call(&c, &res, &ref, 1);
      *r = *deref(&ref);
      return 1;
    }
    case B_GETCWD: {
      char buf[PATH_MAX];
      if (phprt_getcwd(buf, sizeof buf)) set_pstr(r, cstr(buf));
      else set_bool(r, 0);
      return 1;
    }
    case B_STRNCMP:
    case B_STRCASECMP:
    case B_STRNCASECMP: {
      PStr *a = to_str(deref(&args[0])), *b = to_str(deref(&args[1]));
      int64_t la = a->len, lb = b->len;
      if (id != B_STRCASECMP) {
        int64_t n = get_long(deref(&args[2]));
        if (n < 0)
          fatalf("ValueError", "%s(): Argument #3 ($length) must be greater than or equal to 0",
                 id == B_STRNCMP ? "strncmp" : "strncasecmp");
        if (la > n) la = n;
        if (lb > n) lb = n;
      }
      int64_t m = la < lb ? la : lb;
      int c = 0;
      for (int64_t i = 0; i < m && !c; i++) {
        int x = (unsigned char)a->s[i], y = (unsigned char)b->s[i];
        if (id != B_STRNCMP) {
          if (x >= 'A' && x <= 'Z') x += 32;
          if (y >= 'A' && y <= 'Z') y += 32;
        }
        c = x - y;
      }
      if (!c) c = la < lb ? -1 : la > lb;
      set_long(r, c < 0 ? -1 : c > 0);
      return 1;
    }
    case B_GETENV: {
      extern char **environ;
      if (nargs == 0 || deref(&args[0])->tag == PHP_NULL) {
        PArr *a = new_arr(32);
        for (char **e = environ; *e; e++) {
          const char *eq = strchr(*e, '=');
          if (!eq) continue;
          PStr *k = new_str(*e, eq - *e);
          set_pstr(arr_set_cstr(a, k->s), cstr(eq + 1));
        }
        set_parr(r, a);
        return 1;
      }
      const char *v = getenv(to_str(deref(&args[0]))->s);
      if (v) set_pstr(r, cstr(v));
      else set_bool(r, 0);
      return 1;
    }
    case B_TIME: set_long(r, (int64_t)time(NULL)); return 1;
    case B_MICROTIME: {
      struct timeval tv;
      gettimeofday(&tv, NULL);
      if (nargs > 0 && phprt_truthy(&args[0])) {
        set_double(r, (double)tv.tv_sec + (double)tv.tv_usec / 1e6);
      } else {
        char buf[64];
        snprintf(buf, sizeof buf, "%.8F %ld", (double)tv.tv_usec / 1e6, (long)tv.tv_sec);
        set_pstr(r, cstr(buf));
      }
      return 1;
    }
    case B_DISK_FREE_SPACE:
    case B_DISKFREESPACE:
    case B_DISK_TOTAL_SPACE: {
      struct statvfs sv;
      PStr *d = to_str(deref(&args[0]));
      if (statvfs(phprt_fs(d->s), &sv) != 0) {
        warnf("%s(): %s", id == B_DISK_TOTAL_SPACE ? "disk_total_space" : id == B_DISKFREESPACE ? "diskfreespace" : "disk_free_space", strerror(errno));
        set_bool(r, 0);
      } else {
        set_double(r, (double)sv.f_frsize * (double)(id == B_DISK_TOTAL_SPACE ? sv.f_blocks : sv.f_bavail));
      }
      return 1;
    }
    case B_PHP_SAPI_NAME: set_pstr(r, cstr(phprt_http_mode ? "cli-server" : "cli")); return 1;
    case B_PHPVERSION:
      if (nargs > 0 && deref(&args[0])->tag != PHP_NULL) set_bool(r, 0);
      else set_pstr(r, cstr(PHPRT_PHP_VERSION));
      return 1;
    case B_ERROR_REPORTING: {
      int old = error_level;
      if (nargs > 0 && deref(&args[0])->tag != PHP_NULL) error_level = (int)get_long(deref(&args[0]));
      set_long(r, phprt_silence ? (old & 4437) : old); /* under @, only the fatal levels */
      return 1;
    }
    case B_MAIL: {
      /* php's mail() on Unix: the message into the sendmail_path command (its exit status says whether it took it) */
      PStr *to = to_str(deref(&args[0])), *subj = to_str(deref(&args[1])), *msg = to_str(deref(&args[2]));
      Buf hdr = {0};
      const PV *h = nargs > 3 ? deref(&args[3]) : NULL;
      if (h && h->tag == PHP_ARRAY) {
        PArr *a = arr(h);
        for (int64_t e = 0; e < a->n; e++) {
          if (a->vals[e].tag == PHP_UNDEF) continue;
          PStr *k = to_str(&a->keys[e]), *v = to_str(&a->vals[e]);
          if (hdr.n) buf_put(&hdr, "\r\n", 2);
          buf_put(&hdr, k->s, k->len);
          buf_put(&hdr, ": ", 2);
          buf_put(&hdr, v->s, v->len);
        }
      } else if (h && h->tag != PHP_NULL) {
        PStr *v = to_str(h);
        int64_t n = v->len;
        while (n && (v->s[n - 1] == '\r' || v->s[n - 1] == '\n')) n--;
        buf_put(&hdr, v->s, n);
      }
      if (!ini) ini = new_arr(8);
      int64_t e = arr_find_cstr(ini, "sendmail_path");
      PStr *cmd = e >= 0 ? to_str(&ini->vals[e]) : cstr(ini_default("sendmail_path"));
      if (nargs > 4) {
        PStr *extra = to_str(deref(&args[4]));
        if (extra->len) {
          Buf c = {0};
          buf_put(&c, cmd->s, cmd->len);
          buf_put(&c, " ", 1);
          buf_put(&c, extra->s, extra->len);
          cmd = buf_str(&c);
        }
      }
      fflush(NULL);
      FILE *p = popen(cmd->s, "w");
      if (!p) {
        warnf("mail(): Could not execute mail delivery program '%s'", cmd->s);
        set_bool(r, 0);
        return 1;
      }
      fprintf(p, "To: %s\r\n", to->s);
      fprintf(p, "Subject: %s\r\n", subj->s);
      if (hdr.n) {
        fwrite(hdr.p, 1, (size_t)hdr.n, p);
        fputs("\r\n", p);
      }
      fputs("\r\n", p);
      fwrite(msg->s, 1, (size_t)msg->len, p);
      fputs("\r\n", p);
      int st = pclose(p);
      /* EX_OK, or EX_TEMPFAIL (75): queued */
      set_bool(r, st != -1 && WIFEXITED(st) && (WEXITSTATUS(st) == 0 || WEXITSTATUS(st) == 75));
      return 1;
    }
    case B_INI_SET:
    case B_INI_GET: {
      PStr *k = to_str(deref(&args[0]));
      if (!ini) ini = new_arr(8);
      int64_t e = arr_find_cstr(ini, k->s);
      const char *dflt = ini_default(k->s);
      if (e < 0 && !dflt) {
        set_bool(r, 0);
        return 1;
      }
      if (e >= 0) phprt_copy(r, &ini->vals[e]);
      else set_pstr(r, cstr(dflt));
      if (id == B_INI_SET) {
        const PV *v = deref(&args[1]);
        PV s = {0};
        if (v->tag == PHP_TRUE || v->tag == PHP_FALSE) set_pstr(&s, cstr(v->tag == PHP_TRUE ? "1" : ""));
        else if (v->tag == PHP_NULL) set_pstr(&s, cstr(""));
        else set_pstr(&s, to_str(v));
        *arr_set_cstr(ini, k->s) = s;
      }
      return 1;
    }
    case B_MEMORY_GET_USAGE: set_long(r, 2097152); return 1;
    case B_GET_LOADED_EXTENSIONS:
    case B_EXTENSION_LOADED: {
      /* the extensions the runtime stands in for, as php names them */
      static const char *exts[] = {"Core", "date", "pcre", "filter", "hash", "iconv", "json", "random", "Reflection",
                                    "session", "SPL", "standard", "ctype", "dom", "mbstring", "PDO", "pdo_mysql", "pdo_sqlite",
                                    "tokenizer", "mysqli", "fileinfo", "gd", "curl", NULL};
      if (id == B_GET_LOADED_EXTENSIONS) {
        PArr *a = new_arr(20);
        if (!(nargs > 0 && phprt_truthy(&args[0])))
          for (int i = 0; exts[i]; i++) set_pstr(arr_append(a), cstr(exts[i]));
        set_parr(r, a);
        return 1;
      }
      PStr *n = to_str(deref(&args[0]));
      int found = 0;
      for (int i = 0; exts[i]; i++) found |= strcasecmp(exts[i], n->s) == 0;
      set_bool(r, found);
      return 1;
    }
    case B_SET_TIME_LIMIT: set_bool(r, 1); return 1;
    default: return 0;  /* the next dispatcher of builtin_chain (phprt.c) */
  }
}
