/* The request side of `prog --serve` (driver.c): a request's superglobals, php://input, and the response's
 * status and headers as php's built-in server (php -S) sends them. Each request runs in a process of its own, forked
 * from the server before the request came, so this state is the request's own; phprt_http_respond writes the response
 * when the process ends. Included by phprt.c. */

#include <poll.h>

int phprt_http_mode;
static const char *http_body = "";
static int64_t http_body_len;
static char **http_hdrs; /* "Name: value", in the order sent */
static int nhttp_hdrs, caphttp_hdrs;
static int64_t http_code = 200;
static char http_status_line[256]; /* header("HTTP/1.0 404 Nope") */
static int64_t http_status_code;   /* the code of that line */

/* php://input: the request's body (empty in the CLI) */
static FILE *php_input(void) {
  FILE *f = tmpfile();
  if (f && http_body_len) fwrite(http_body, 1, (size_t)http_body_len, f);
  if (f) rewind(f);
  return f;
}

static int hdr_name_is(const char *h, const char *name, size_t n) {
  return strncasecmp(h, name, n) == 0 && (h[n] == ':' || h[n] == 0);
}

static void hdr_remove(const char *name, size_t n) {
  int j = 0;
  for (int i = 0; i < nhttp_hdrs; i++) {
    if (hdr_name_is(http_hdrs[i], name, n)) free(http_hdrs[i]);
    else http_hdrs[j++] = http_hdrs[i];
  }
  nhttp_hdrs = j;
}

static void hdr_add(const char *h, size_t len) {
  if (nhttp_hdrs == caphttp_hdrs) {
    caphttp_hdrs = caphttp_hdrs ? caphttp_hdrs * 2 : 16;
    http_hdrs = realloc(http_hdrs, sizeof(char *) * (size_t)caphttp_hdrs);
  }
  char *c = xalloc(len + 1);
  memcpy(c, h, len);
  c[len] = 0;
  http_hdrs[nhttp_hdrs++] = c;
}

/* header(LINE, REPLACE, CODE) */
static void http_header(PStr *line, int replace, int64_t code) {
  const char *s = line->s;
  int64_t n = line->len;
  if (memchr(s, '\n', (size_t)n) || memchr(s, '\r', (size_t)n)) {
    warnf("Header may not contain more than a single header, new line detected");
    return;
  }
  if (n == 0) return;
  if (n >= 5 && !strncasecmp(s, "HTTP/", 5)) {
    /* a status line: its code, and the line as written */
    const char *sp = memchr(s, ' ', (size_t)n);
    if (sp) {
      int64_t c = strtoll(sp + 1, NULL, 10);
      if (c > 0) {
        http_code = http_status_code = c;
        snprintf(http_status_line, sizeof http_status_line, "%.*s", (int)n, s);
      }
    }
    return;
  }
  const char *colon = memchr(s, ':', (size_t)n);
  if (!colon) return;
  size_t nl = (size_t)(colon - s);
  while (nl > 0 && (s[nl - 1] == ' ' || s[nl - 1] == '\t')) nl--;
  const char *v = colon + 1;
  while (v < s + n && (*v == ' ' || *v == '\t')) v++;
  if (replace) hdr_remove(s, nl);
  Buf b = {0};
  if (replace && nl == 12 && !strncasecmp(s, "Content-Type", 12) && !strncasecmp(v, "text/", 5) &&
      !strcasestr(v, "charset")) {
    /* php adds default_charset to a text type, and writes the header anew */
    buf_puts(&b, "Content-type: ");
    buf_put(&b, v, s + n - v);
    buf_puts(&b, ";charset=UTF-8");
  } else {
    buf_put(&b, s, n);
  }
  hdr_add(b.p, (size_t)b.n);
  free(b.p);
  if (nl == 8 && !strncasecmp(s, "Location", 8) && code <= 0 && http_code != 201 &&
      !(http_code >= 300 && http_code < 400))
    http_code = 302;
  if (code > 0) http_code = code;
}

static const char *cookie_date(int64_t t, char *buf, size_t n) {
  time_t tt = (time_t)t;
  struct tm tm;
  gmtime_r(&tt, &tm);
  strftime(buf, n, "%a, %d %b %Y %H:%M:%S GMT", &tm);
  return buf;
}

/* setcookie / setrawcookie (RAW) */
static int http_setcookie(PV *r, PV *args, int nargs, int raw) {
  const char *fn = raw ? "setrawcookie" : "setcookie";
  PStr *name = to_str(deref(&args[0]));
  PStr *value = nargs > 1 ? to_str(deref(&args[1])) : cstr("");
  int64_t expires = 0;
  PStr *path = cstr(""), *domain = cstr(""), *samesite = cstr("");
  int secure = 0, httponly = 0;
  if (nargs > 2 && deref(&args[2])->tag == PHP_ARRAY) {
    PArr *o = arr(deref(&args[2]));
    for (int64_t e = 0; e < o->n; e++) {
      if (o->keys[e].tag != PHP_STRING) continue;
      const char *k = str(&o->keys[e])->s;
      const PV *v = deref(&o->vals[e]);
      if (!strcasecmp(k, "expires")) expires = get_long(v);
      else if (!strcasecmp(k, "path")) path = to_str(v);
      else if (!strcasecmp(k, "domain")) domain = to_str(v);
      else if (!strcasecmp(k, "secure")) secure = phprt_truthy(v);
      else if (!strcasecmp(k, "httponly")) httponly = phprt_truthy(v);
      else if (!strcasecmp(k, "samesite")) samesite = to_str(v);
      else phprt_throw_new("ValueError", "setcookie(): option \"" /* php names the option */ "\" is invalid");
    }
  } else {
    if (nargs > 2) expires = get_long(deref(&args[2]));
    if (nargs > 3) path = to_str(deref(&args[3]));
    if (nargs > 4) domain = to_str(deref(&args[4]));
    if (nargs > 5) secure = phprt_truthy(deref(&args[5]));
    if (nargs > 6) httponly = phprt_truthy(deref(&args[6]));
  }
  char msg[256];
  if (name->len == 0) {
    snprintf(msg, sizeof msg, "%s(): Argument #1 ($name) cannot be empty", fn);
    phprt_throw_new("ValueError", msg);
  }
  if (strpbrk(name->s, "=,; \t\r\n\013\014")) {
    snprintf(msg, sizeof msg,
             "%s(): Argument #1 ($name) cannot contain \"=\", \",\", \";\", \" \", \"\\t\", \"\\r\", \"\\n\", "
             "\"\\013\", or \"\\014\"",
             fn);
    phprt_throw_new("ValueError", msg);
  }
  if (raw && strpbrk(value->s, ",; \t\r\n\013\014")) {
    snprintf(msg, sizeof msg,
             "%s(): Argument #2 ($value) cannot contain \",\", \";\", \" \", \"\\t\", \"\\r\", \"\\n\", \"\\013\", "
             "or \"\\014\"",
             fn);
    phprt_throw_new("ValueError", msg);
  }
  if (phprt_output_started) {
    headers_sent_warning();
    set_bool(r, 0);
    return 1;
  }
  Buf b = {0};
  char d[64];
  buf_puts(&b, "Set-Cookie: ");
  buf_put(&b, name->s, name->len);
  buf_puts(&b, "=");
  if (value->len == 0) {
    buf_puts(&b, "deleted; expires=");
    buf_puts(&b, cookie_date(1, d, sizeof d));
    buf_puts(&b, "; Max-Age=0");
  } else {
    PStr *ev = raw ? value : url_encode(value, 1);
    buf_put(&b, ev->s, ev->len);
    if (expires > 0) {
      int64_t age = expires - (int64_t)time(NULL);
      buf_puts(&b, "; expires=");
      buf_puts(&b, cookie_date(expires, d, sizeof d));
      snprintf(d, sizeof d, "; Max-Age=%lld", (long long)(age > 0 ? age : 0));
      buf_puts(&b, d);
    }
  }
  if (path->len) {
    buf_puts(&b, "; path=");
    buf_put(&b, path->s, path->len);
  }
  if (domain->len) {
    buf_puts(&b, "; domain=");
    buf_put(&b, domain->s, domain->len);
  }
  if (secure) buf_puts(&b, "; secure");
  if (httponly) buf_puts(&b, "; HttpOnly");
  if (samesite->len) {
    buf_puts(&b, "; SameSite=");
    buf_put(&b, samesite->s, samesite->len);
  }
  hdr_add(b.p, (size_t)b.n);
  free(b.p);
  set_bool(r, 1);
  return 1;
}

/* header, header_remove, headers_list, http_response_code, setcookie, setrawcookie under --serve */
static int http_header_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_HEADER:
      if (phprt_output_started) headers_sent_warning();
      else
        http_header(to_str(deref(&args[0])), nargs > 1 ? phprt_truthy(deref(&args[1])) : 1,
                    nargs > 2 ? get_long(deref(&args[2])) : 0);
      set_null(r);
      return 1;
    case B_HEADER_REMOVE:
      if (phprt_output_started) headers_sent_warning();
      else if (nargs > 0 && deref(&args[0])->tag != PHP_NULL) {
        PStr *n = to_str(deref(&args[0]));
        hdr_remove(n->s, (size_t)n->len);
      } else {
        while (nhttp_hdrs) free(http_hdrs[--nhttp_hdrs]);
      }
      set_null(r);
      return 1;
    case B_HEADERS_LIST: {
      PArr *a = new_arr(nhttp_hdrs + 1);
      int typed = 0;
      for (int i = 0; i < nhttp_hdrs; i++) {
        set_pstr(arr_append(a), cstr(http_hdrs[i]));
        if (hdr_name_is(http_hdrs[i], "Content-Type", 12)) typed = 1;
      }
      /* once sent, the list has the default type too */
      if (phprt_output_started && !typed) set_pstr(arr_append(a), cstr("Content-type: text/html; charset=UTF-8"));
      set_parr(r, a);
      return 1;
    }
    case B_HTTP_RESPONSE_CODE:
      set_long(r, http_code);
      if (nargs > 0 && deref(&args[0])->tag != PHP_NULL) {
        if (phprt_output_started) {
          warnf("http_response_code(): Cannot set response code - headers already sent (output started at "
                "%s:%d)",
                output_file, output_line);
          set_bool(r, 0);
        } else {
          http_code = get_long(deref(&args[0]));
        }
      }
      return 1;
    case B_SETCOOKIE: return http_setcookie(r, args, nargs, 0);
    case B_SETRAWCOOKIE: return http_setcookie(r, args, nargs, 1);
  }
  return 0;
}

static PStr *long_str(int64_t n) {
  char t[32];
  snprintf(t, sizeof t, "%lld", (long long)n);
  return cstr(t);
}

static void set_global_arr(const char *name, PArr *a) { set_parr(phprt_global_slot(name), a); }

/* "a=1&b[]=2" into OUT, as parse_str does */
static void http_parse_query(PArr *out, const char *p, const char *end) {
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
}

/* "a=1; b=2": the cookie's value is rawurldecoded ("+" stays) */
static void http_parse_cookies(PArr *out, const char *p) {
  const char *end = p + strlen(p);
  while (p < end) {
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    const char *semi = memchr(p, ';', (size_t)(end - p));
    const char *pe = semi ? semi : end;
    const char *eq = memchr(p, '=', (size_t)(pe - p));
    if (pe > p) {
      PStr *k = url_decode(new_str(p, (eq ? eq : pe) - p), 1);
      PV v = {0};
      set_pstr(&v, eq ? url_decode(new_str(eq + 1, pe - eq - 1), 1) : cstr(""));
      /* the first of two cookies with one name wins */
      if (arr_find_cstr(out, k->s) < 0) parse_str_pair(out, k, &v);
    }
    p = semi ? semi + 1 : end;
  }
}

static const char *mem_find(const char *h, size_t hn, const char *n, size_t nn) {
  if (nn == 0 || hn < nn) return NULL;
  for (size_t i = 0; i + nn <= hn; i++)
    if (h[i] == n[0] && !memcmp(h + i, n, nn)) return h + i;
  return NULL;
}

/* a parameter of a header value: name="x" or name=x */
static PStr *hdr_param(const char *v, const char *end, const char *name) {
  size_t nn = strlen(name);
  for (const char *p = v; p + nn < end; p++) {
    if ((p == v || p[-1] == ';' || p[-1] == ' ') && !strncasecmp(p, name, nn) && p[nn] == '=') {
      p += nn + 1;
      if (*p == '"') {
        const char *q = memchr(p + 1, '"', (size_t)(end - p - 1));
        if (!q) q = end;
        return new_str(p + 1, q - p - 1);
      }
      const char *q = p;
      while (q < end && *q != ';' && *q != ' ') q++;
      return new_str(p, q - p);
    }
  }
  return NULL;
}

/* multipart/form-data: the fields into POST, the files (to temporary files) into FILES */
static void http_parse_multipart(PArr *post, PArr *files, const char *ctype) {
  PStr *bnd = hdr_param(ctype, ctype + strlen(ctype), "boundary");
  if (!bnd || !bnd->len) return;
  Buf delim = {0};
  buf_puts(&delim, "--");
  buf_put(&delim, bnd->s, bnd->len);
  const char *p = http_body, *end = http_body + http_body_len;
  const char *d = mem_find(p, (size_t)(end - p), delim.p, (size_t)delim.n);
  while (d) {
    p = d + delim.n;
    if (p + 2 <= end && p[0] == '-' && p[1] == '-') break;
    if (p + 2 <= end && p[0] == '\r' && p[1] == '\n') p += 2;
    const char *hend = mem_find(p, (size_t)(end - p), "\r\n\r\n", 4);
    if (!hend) break;
    const char *data = hend + 4;
    const char *next = mem_find(data, (size_t)(end - data), delim.p, (size_t)delim.n);
    if (!next) break;
    const char *dend = next;
    if (dend - 2 >= data && dend[-2] == '\r' && dend[-1] == '\n') dend -= 2;
    PStr *name = NULL, *filename = NULL, *ptype = NULL;
    for (const char *l = p; l < hend;) {
      const char *le = mem_find(l, (size_t)(hend - l), "\r\n", 2);
      if (!le) le = hend;
      if (!strncasecmp(l, "Content-Disposition:", 20)) {
        name = hdr_param(l + 20, le, "name");
        filename = hdr_param(l + 20, le, "filename");
      } else if (!strncasecmp(l, "Content-Type:", 13)) {
        const char *t = l + 13;
        while (t < le && *t == ' ') t++;
        ptype = new_str(t, le - t);
      }
      l = le + 2;
    }
    if (name) {
      PV v = {0};
      if (filename) {
        char tmpl[] = "/tmp/phpXXXXXX";
        int fd = filename->len ? mkstemp(tmpl) : -1;
        int64_t err = filename->len ? 0 : 4; /* UPLOAD_ERR_NO_FILE */
        if (fd >= 0) {
          if (write(fd, data, (size_t)(dend - data)) < 0) err = 7;
          close(fd);
        }
        PArr *f = new_arr(8);
        set_pstr(arr_set_cstr(f, "name"), filename);
        set_pstr(arr_set_cstr(f, "full_path"), filename);
        set_pstr(arr_set_cstr(f, "type"), ptype ? ptype : cstr(""));
        set_pstr(arr_set_cstr(f, "tmp_name"), cstr(fd >= 0 ? tmpl : ""));
        set_long(arr_set_cstr(f, "error"), err);
        set_long(arr_set_cstr(f, "size"), fd >= 0 ? dend - data : 0);
        set_parr(&v, f);
        parse_str_pair(files, name, &v);
      } else {
        set_pstr(&v, new_str(data, dend - data));
        parse_str_pair(post, name, &v);
      }
    }
    d = next;
  }
  free(delim.p);
}

static void http_merge_into(PArr *dst, PArr *src) {
  for (int64_t e = 0; e < src->n; e++) *arr_lookup_w(dst, &src->keys[e]) = pv_copy(&src->vals[e]);
}

static const PHttpReq *http_req;

/* The request's superglobals, $_SERVER as php -S fills it */
void phprt_http_begin(const PHttpReq *q) {
  http_req = q;
  phprt_http_mode = 1;
  phprt_set_sapi("cli-server");
  http_body = q->body ? q->body : "";
  http_body_len = q->body_len;
  {
    char h[64];
    int n = snprintf(h, sizeof h, "X-Powered-By: PHP/%s", PHPRT_PHP_VERSION);
    hdr_add(h, (size_t)n);
  }
  const char *qs = strchr(q->uri, '?');
  PArr *server = new_arr(48);
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  set_pstr(arr_set_cstr(server, "DOCUMENT_ROOT"), cstr(q->docroot));
  set_pstr(arr_set_cstr(server, "REMOTE_ADDR"), cstr(q->remote_addr));
  set_pstr(arr_set_cstr(server, "REMOTE_PORT"), long_str(q->remote_port));
  {
    char sw[64];
    snprintf(sw, sizeof sw, "PHP/%s (Development Server)", PHPRT_PHP_VERSION);
    set_pstr(arr_set_cstr(server, "SERVER_SOFTWARE"), cstr(sw));
  }
  set_pstr(arr_set_cstr(server, "SERVER_PROTOCOL"), cstr(q->protocol));
  set_pstr(arr_set_cstr(server, "SERVER_NAME"), cstr(q->server_name));
  set_pstr(arr_set_cstr(server, "SERVER_PORT"), long_str(q->server_port));
  set_pstr(arr_set_cstr(server, "REQUEST_URI"), cstr(q->uri));
  set_pstr(arr_set_cstr(server, "REQUEST_METHOD"), cstr(q->method));
  set_pstr(arr_set_cstr(server, "SCRIPT_NAME"), cstr(q->script_name));
  set_pstr(arr_set_cstr(server, "SCRIPT_FILENAME"), cstr(q->script_filename));
  Buf self = {0};
  buf_puts(&self, q->script_name);
  if (q->path_info) {
    set_pstr(arr_set_cstr(server, "PATH_INFO"), cstr(q->path_info));
    buf_puts(&self, q->path_info);
  }
  set_pstr(arr_set_cstr(server, "PHP_SELF"), buf_str(&self));
  if (qs) set_pstr(arr_set_cstr(server, "QUERY_STRING"), cstr(qs + 1));
  const char *ctype = NULL, *cookie = NULL;
  for (int i = 0; i < q->nheaders; i++) {
    const char *hn = q->headers[i].name, *hv = q->headers[i].value;
    Buf k = {0};
    buf_puts(&k, "HTTP_");
    for (const char *c = hn; *c; c++) {
      char u = *c == '-' ? '_' : (char)toupper((unsigned char)*c);
      buf_put(&k, &u, 1);
    }
    set_pstr(arr_set_cstr(server, k.p), cstr(hv));
    free(k.p);
    if (!strcasecmp(hn, "Content-Type")) {
      ctype = hv;
      set_pstr(arr_set_cstr(server, "CONTENT_TYPE"), cstr(hv));
    } else if (!strcasecmp(hn, "Content-Length")) {
      set_pstr(arr_set_cstr(server, "CONTENT_LENGTH"), cstr(hv));
    } else if (!strcasecmp(hn, "Cookie")) {
      cookie = hv;
    }
  }
  set_double(arr_set_cstr(server, "REQUEST_TIME_FLOAT"), (double)ts.tv_sec + ts.tv_nsec / 1e9);
  set_long(arr_set_cstr(server, "REQUEST_TIME"), (int64_t)ts.tv_sec);
  PArr *av = new_arr(2);
  if (qs) set_pstr(arr_append(av), cstr(qs + 1));
  set_parr(arr_set_cstr(server, "argv"), av);
  set_long(arr_set_cstr(server, "argc"), av->n);

  PArr *get = new_arr(8), *post = new_arr(8), *cookies = new_arr(8), *files = new_arr(4), *req = new_arr(8);
  if (qs) http_parse_query(get, qs + 1, qs + strlen(qs));
  if (!strcasecmp(q->method, "POST") && ctype) {
    if (!strncasecmp(ctype, "application/x-www-form-urlencoded", 33))
      http_parse_query(post, http_body, http_body + http_body_len);
    else if (!strncasecmp(ctype, "multipart/form-data", 19))
      http_parse_multipart(post, files, ctype);
  }
  if (cookie) http_parse_cookies(cookies, cookie);
  http_merge_into(req, get);
  http_merge_into(req, post);
  http_merge_into(req, cookies);
  set_global_arr("_SERVER", server);
  set_global_arr("_GET", get);
  set_global_arr("_POST", post);
  set_global_arr("_COOKIE", cookies);
  set_global_arr("_FILES", files);
  set_global_arr("_REQUEST", req);
  PArr *gav = new_arr(2);
  set_global_arr("argv", gav);
  set_long(phprt_global_slot("argc"), 0);
}

/* php -S's reason phrases (php_cli_server's status map) */
static const char *http_reason(int64_t code) {
  switch (code) {
    case 100: return "Continue";
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 203: return "Non-Authoritative Information";
    case 204: return "No Content";
    case 205: return "Reset Content";
    case 206: return "Partial Content";
    case 300: return "Multiple Choices";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 305: return "Use Proxy";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 402: return "Payment Required";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 406: return "Not Acceptable";
    case 407: return "Proxy Authentication Required";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Request Entity Too Large";
    case 414: return "Request-URI Too Long";
    case 415: return "Unsupported Media Type";
    case 416: return "Requested Range Not Satisfiable";
    case 417: return "Expectation Failed";
    case 426: return "Upgrade Required";
    case 428: return "Precondition Required";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 451: return "Unavailable For Legal Reasons";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 505: return "HTTP Version Not Supported";
    case 506: return "Variant Also Negotiates";
    case 511: return "Network Authentication Required";
  }
  return "Unknown Status Code";
}

static void write_all(int fd, const char *p, size_t n) {
  while (n > 0) {
    ssize_t w = write(fd, p, n);
    if (w < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) { /* the server's socket is non-blocking */
        struct pollfd pf = {.fd = fd, .events = POLLOUT};
        poll(&pf, 1, -1);
        continue;
      }
      return;
    }
    p += w;
    n -= (size_t)w;
  }
}

/* The response: status line, php -S's own headers, the script's headers, then BODY (none for HEAD). A script that
 * ended with a fatal error (STATUS 255) before any output answers 500. Returns the status code.
 * *KEEP says whether the client asked to keep the connection: if it did and the response can say its length, the
 * response says Connection: keep-alive and Content-Length, else Connection: close (php -S's only answer) and *KEEP
 * becomes 0. */
int64_t phprt_http_respond(int fd, const char *body, size_t len, int status, int *keep) {
  int64_t code = http_code;
  int fatal = status == 255 && !phprt_output_started;
  if (fatal) code = 500;
  Buf b = {0};
  char line[512];
  if (fatal) snprintf(line, sizeof line, "HTTP/1.0 500 Internal Server Error\r\n");
  else if (http_status_line[0] && code == http_status_code) snprintf(line, sizeof line, "%s\r\n", http_status_line);
  else snprintf(line, sizeof line, "HTTP/1.1 %lld %s\r\n", (long long)code, http_reason(code));
  buf_puts(&b, line);
  const char *host = NULL;
  for (int i = 0; http_req && i < http_req->nheaders; i++)
    if (!strcasecmp(http_req->headers[i].name, "Host")) host = http_req->headers[i].value;
  if (host) {
    buf_puts(&b, "Host: ");
    buf_puts(&b, host);
    buf_puts(&b, "\r\n");
  }
  int dated = 0; /* php -S leaves out its Date when the script sent one */
  for (int i = 0; i < nhttp_hdrs; i++) dated |= hdr_name_is(http_hdrs[i], "Date", 4);
  if (!dated) {
    time_t now = time(NULL);
    char d[64];
    buf_puts(&b, "Date: ");
    buf_puts(&b, cookie_date((int64_t)now, d, sizeof d));
    buf_puts(&b, "\r\n");
  }
  int bodyless = (code >= 100 && code < 200) || code == 204 || code == 304, sized = 0;
  if (fatal || !strncmp(line, "HTTP/1.0", 8) || (bodyless && len)) *keep = 0;
  for (int i = 0; *keep && i < nhttp_hdrs; i++) {
    const char *v = strchr(http_hdrs[i], ':');
    v = v ? v + 1 + strspn(v + 1, " \t") : "";
    if (hdr_name_is(http_hdrs[i], "Transfer-Encoding", 17)) *keep = 0;
    else if (hdr_name_is(http_hdrs[i], "Connection", 10) && !strncasecmp(v, "close", 5)) *keep = 0;
    else if (hdr_name_is(http_hdrs[i], "Content-Length", 14)) {
      if (strtoull(v, NULL, 10) != len) *keep = 0;
      sized = 1;
    }
  }
  if (*keep) {
    buf_puts(&b, "Connection: keep-alive\r\n");
    if (!sized && !bodyless) {
      snprintf(line, sizeof line, "Content-Length: %zu\r\n", len);
      buf_puts(&b, line);
    }
  } else {
    buf_puts(&b, "Connection: close\r\n");
  }
  int has_type = 0;
  for (int i = 0; i < nhttp_hdrs; i++) {
    if (hdr_name_is(http_hdrs[i], "Content-Type", 12)) has_type = 1;
    buf_puts(&b, http_hdrs[i]);
    buf_puts(&b, "\r\n");
  }
  if (!has_type) buf_puts(&b, "Content-type: text/html; charset=UTF-8\r\n");
  buf_puts(&b, "\r\n");
  write_all(fd, b.p, (size_t)b.n);
  free(b.p);
  if (!(http_req && !strcasecmp(http_req->method, "HEAD"))) write_all(fd, body, len);
  return code;
}
