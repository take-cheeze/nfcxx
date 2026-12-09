/* The entry point of a program lowered by the PHP front end (tools/phpfe): registers the compiled files
 * (phprt_files_init, written by scripts/php-build.sh) after the classes written in PHP (runtime/spl.php,
 * runtime/reflection.php, runtime/date.php), fills the CLI's global variables, runs the entry file
 * (phprt_entry) and exits with status 0, as the CLI does when the script ends without exit(). An uncaught exception
 * ends the program from the runtime (status 255).
 *
 * `prog --serve HOST:PORT [-t DOCROOT]` serves HTTP as php's built-in server (php -S HOST:PORT -t DOCROOT) does: a
 * libuv loop accepts the connections and reads each request with http_parser. A request for a PHP script (the file the
 * path names, DOCROOT/index.php when none) goes to a worker: a process forked from the loop before the request came,
 * waiting with the state the preludes left. It gets the connection's socket and the parsed request over a socket pair,
 * runs the script with the request's superglobals (phprt_http.inc), writes the response when the script ends, tells
 * the loop whether the connection stays open and exits. The spare each waiting worker forked takes its place
 * (worker_main), PHP_CLI_SERVER_WORKERS of them waiting, 4 when unset. Other files under DOCROOT, and 404s, the loop
 * sends itself.
 * A connection is kept open (HTTP/1.1 keep-alive, pipelined requests answered in order) unless the client asks for
 * Connection: close, as php -S always answers; an idle one is closed after KEEP_ALIVE_MS. DOCROOT defaults to the
 * entry file's directory. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <http_parser.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "phprt.h"

extern void phprt_files_init(void);
extern const char phprt_entry[];
extern void php_file_spl(PV *, PV *, int, PObj *, PClass *);
extern void php_file_reflection(PV *, PV *, int, PObj *, PClass *);
extern void php_file_date(PV *, PV *, int, PObj *, PClass *);
extern void php_file_dom(PV *, PV *, int, PObj *, PClass *);
extern void php_file_random(PV *, PV *, int, PObj *, PClass *);
extern void php_file_curl(PV *, PV *, int, PObj *, PClass *);
extern void php_file_gd(PV *, PV *, int, PObj *, PClass *);
extern void php_file_fileinfo(PV *, PV *, int, PObj *, PClass *);
extern void php_file_mysqli(PV *, PV *, int, PObj *, PClass *);
extern void phprt_shutdown(void);

/* ---------------------------------------------------------------- the server */

static char docroot[PATH_MAX];
static char server_name[256];
static int server_port;
static uv_tcp_t server;

typedef struct {
  char *p;
  size_t n, cap;
} Str;

static void str_add(Str *s, const char *p, size_t n) {
  if (s->n + n + 1 > s->cap) {
    s->cap = (s->n + n + 1) * 2;
    s->p = realloc(s->p, s->cap);
    if (!s->p) abort();
  }
  memcpy(s->p + s->n, p, n);
  s->n += n;
  s->p[s->n] = 0;
}
static void str_adds(Str *s, const char *p) { str_add(s, p, strlen(p)); }

typedef struct {
  uv_tcp_t tcp;
  uv_timer_t idle; /* closes a kept connection nobody uses */
  http_parser parser;
  Str url, body;
  Str *names, *values;
  int nhdr, caphdr;
  int in_value; /* the last header callback was a value */
  int done;     /* the request is complete */
  Str in;       /* bytes read and not parsed yet: the next pipelined requests */
  size_t in_off;
  int busy;     /* a response is being written: nothing is read meanwhile */
  int reading, closing, handles;
  int keep;     /* the response being written leaves the connection open */
  char peer[64];
  int port;
} Conn;

enum { KEEP_ALIVE_MS = 15000 };

static void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_line(const char *fmt, ...) {
  char d[64];
  time_t now = time(NULL);
  struct tm tm;
  localtime_r(&now, &tm);
  strftime(d, sizeof d, "%a %b %e %H:%M:%S %Y", &tm);
  fprintf(stderr, "[%s] ", d);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}

static int on_url(http_parser *p, const char *at, size_t n) {
  str_add(&((Conn *)p->data)->url, at, n);
  return 0;
}
static int on_header_field(http_parser *p, const char *at, size_t n) {
  Conn *c = p->data;
  if (c->nhdr == 0 || c->in_value) {
    if (c->nhdr == c->caphdr) {
      c->caphdr = c->caphdr ? c->caphdr * 2 : 16;
      c->names = realloc(c->names, sizeof(Str) * (size_t)c->caphdr);
      c->values = realloc(c->values, sizeof(Str) * (size_t)c->caphdr);
    }
    memset(&c->names[c->nhdr], 0, sizeof(Str));
    memset(&c->values[c->nhdr], 0, sizeof(Str));
    str_add(&c->values[c->nhdr], "", 0);
    c->nhdr++;
    c->in_value = 0;
  }
  str_add(&c->names[c->nhdr - 1], at, n);
  return 0;
}
static int on_header_value(http_parser *p, const char *at, size_t n) {
  Conn *c = p->data;
  c->in_value = 1;
  if (c->nhdr) str_add(&c->values[c->nhdr - 1], at, n);
  return 0;
}
static int on_body(http_parser *p, const char *at, size_t n) {
  str_add(&((Conn *)p->data)->body, at, n);
  return 0;
}
static int on_message_complete(http_parser *p) {
  ((Conn *)p->data)->done = 1;
  http_parser_pause(p, 1);
  return 0;
}

static http_parser_settings settings = {
    .on_url = on_url,
    .on_header_field = on_header_field,
    .on_header_value = on_header_value,
    .on_body = on_body,
    .on_message_complete = on_message_complete,
};

static void reset_request(Conn *c) {
  free(c->url.p);
  free(c->body.p);
  for (int i = 0; i < c->nhdr; i++) {
    free(c->names[i].p);
    free(c->values[i].p);
  }
  c->url = c->body = (Str){0};
  c->nhdr = 0;
  c->in_value = c->done = 0;
  http_parser_init(&c->parser, HTTP_REQUEST);
  c->parser.data = c;
}

static void conn_freed(uv_handle_t *h) {
  Conn *c = h->data;
  if (--c->handles) return;
  reset_request(c);
  free(c->names);
  free(c->values);
  free(c->in.p);
  free(c);
}

static void conn_close(Conn *c) {
  if (c->closing) return;
  c->closing = 1;
  uv_close((uv_handle_t *)&c->idle, conn_freed);
  uv_close((uv_handle_t *)&c->tcp, conn_freed);
}

static void write_all(int fd, const char *p, size_t n) {
  while (n > 0) {
    ssize_t w = write(fd, p, n);
    if (w < 0) {
      if (errno == EINTR) continue;
      return;
    }
    p += w;
    n -= (size_t)w;
  }
}

static const char *hdr(Conn *c, const char *name) {
  for (int i = 0; i < c->nhdr; i++)
    if (!strcasecmp(c->names[i].p, name)) return c->values[i].p;
  return NULL;
}

/* the start of a response that is not a script's: status line and php -S's headers */
static void plain_head(Str *o, Conn *c, const char *status) {
  if (!strncmp(status, "400", 3)) c->keep = 0;
  char d[64];
  time_t now = time(NULL);
  struct tm tm;
  gmtime_r(&now, &tm);
  strftime(d, sizeof d, "%a, %d %b %Y %H:%M:%S GMT", &tm);
  str_adds(o, "HTTP/1.1 ");
  str_adds(o, status);
  str_adds(o, "\r\n");
  const char *host = hdr(c, "Host");
  if (host) {
    str_adds(o, "Host: ");
    str_adds(o, host);
    str_adds(o, "\r\n");
  }
  str_adds(o, "Date: ");
  str_adds(o, d);
  str_adds(o, c->keep ? "\r\nConnection: keep-alive\r\n" : "\r\nConnection: close\r\n");
}

static void html_escape(Str *o, const char *s) {
  for (; *s; s++) {
    if (*s == '<') str_adds(o, "&lt;");
    else if (*s == '>') str_adds(o, "&gt;");
    else if (*s == '&') str_adds(o, "&amp;");
    else if (*s == '"') str_adds(o, "&quot;");
    else str_add(o, s, 1);
  }
}

static void send_error(Str *out, Conn *c, const char *path, int code, const char *reason, const char *text) {
  Str body = {0}, o = {0};
  char t[64];
  str_adds(&body, "<!doctype html><html><head><title>");
  snprintf(t, sizeof t, "%d %s", code, reason);
  str_adds(&body, t);
  str_adds(&body,
           "</title><style>\n"
           "body { background-color: #fcfcfc; color: #333333; margin: 0; padding:0; }\n"
           "h1 { font-size: 1.5em; font-weight: normal; background-color: #9999cc; min-height:2em; line-height:2em; "
           "border-bottom: 1px inset black; margin: 0; }\n"
           "h1, p { padding-left: 10px; }\n"
           "code.url { background-color: #eeeeee; font-family:monospace; padding:0 2px;}\n"
           "</style>\n</head><body><h1>");
  str_adds(&body, reason);
  str_adds(&body, "</h1><p>");
  if (code == 404) {
    str_adds(&body, "The requested resource <code class=\"url\">");
    html_escape(&body, path);
    str_adds(&body, "</code> was not found on this server.");
  } else {
    str_adds(&body, text);
  }
  str_adds(&body, "</p></body></html>");
  plain_head(&o, c, t);
  snprintf(t, sizeof t, "%zu", body.n);
  str_adds(&o, "Content-Type: text/html; charset=UTF-8\r\nContent-Length: ");
  str_adds(&o, t);
  str_adds(&o, "\r\n\r\n");
  if (strcasecmp(http_method_str(c->parser.method), "HEAD")) str_add(&o, body.p, body.n);
  *out = o;
  free(body.p);
}

static const char *mime_type(const char *path) {
  static const char *const types[][2] = {
      {"html", "text/html"},       {"htm", "text/html"},        {"css", "text/css"},
      {"js", "text/javascript"},   {"mjs", "text/javascript"},  {"json", "application/json"},
      {"txt", "text/plain"},       {"xml", "text/xml"},         {"svg", "image/svg+xml"},
      {"png", "image/png"},        {"jpg", "image/jpeg"},       {"jpeg", "image/jpeg"},
      {"gif", "image/gif"},        {"webp", "image/webp"},      {"ico", "image/vnd.microsoft.icon"},
      {"woff", "font/woff"},       {"woff2", "font/woff2"},     {"ttf", "font/ttf"},
      {"pdf", "application/pdf"},  {"map", "application/json"}, {"wasm", "application/wasm"},
  };
  const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
  if (!dot || (slash && dot < slash)) return NULL;
  for (size_t i = 0; i < sizeof types / sizeof types[0]; i++)
    if (!strcasecmp(dot + 1, types[i][0])) return types[i][1];
  return NULL;
}

static void send_static(Str *out, Conn *c, const char *file) {
  FILE *f = fopen(phprt_fs(file), "rb");
  if (!f) {
    send_error(out, c, file, 403, "Forbidden", "");
    return;
  }
  Str body = {0}, o = {0};
  char chunk[65536];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) str_add(&body, chunk, n);
  fclose(f);
  plain_head(&o, c, "200 OK");
  const char *t = mime_type(file);
  if (t) {
    str_adds(&o, "Content-Type: ");
    str_adds(&o, t);
    if (!strncmp(t, "text/", 5)) str_adds(&o, "; charset=UTF-8");
    str_adds(&o, "\r\n");
  }
  char len[32];
  snprintf(len, sizeof len, "%zu", body.n);
  str_adds(&o, "Content-Length: ");
  str_adds(&o, len);
  str_adds(&o, "\r\n\r\n");
  if (strcasecmp(http_method_str(c->parser.method), "HEAD") && body.n) str_add(&o, body.p, body.n);
  *out = o;
  free(body.p);
}

static int is_file(const char *p) {
  struct stat st;
  return stat(phprt_fs(p), &st) == 0 && S_ISREG(st.st_mode);
}
static int is_dir(const char *p) {
  struct stat st;
  return stat(phprt_fs(p), &st) == 0 && S_ISDIR(st.st_mode);
}

static int hexv(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

/* The request's path (decoded, without the query) to a file under DOCROOT, as php -S finds it: the file itself, a
 * directory's index.php or index.html, else the nearest such index above it (a path whose last part has no dot),
 * the rest of the path being PATH_INFO. Returns 0 when nothing is found. */
static int dir_index(const char *full, const char *cur, char *file, size_t fn, char *script, size_t sn) {
  static const char *const idx[] = {"index.php", "index.html"};
  for (int i = 0; i < 2; i++) {
    char f[PATH_MAX * 2 + 16];
    snprintf(f, sizeof f, "%s/%s", full, idx[i]);
    if (is_file(f)) {
      snprintf(file, fn, "%s", f);
      snprintf(script, sn, "%s/%s", strcmp(cur, "/") ? cur : "", idx[i]);
      return 1;
    }
  }
  return 0;
}

static int translate(const char *path, char *file, size_t fn, char *script, size_t sn, char **path_info) {
  *path_info = NULL;
  for (const char *p = path; (p = strstr(p, "/..")); p++)
    if (p[3] == '/' || p[3] == 0) return 0;
  char cur[PATH_MAX], full[PATH_MAX * 2];
  snprintf(cur, sizeof cur, "%s", path);
  size_t n = strlen(cur);
  while (n > 1 && cur[n - 1] == '/') cur[--n] = 0;
  int has_dot = strchr(strrchr(cur, '/'), '.') != NULL;
  snprintf(full, sizeof full, "%s%s", docroot, strcmp(cur, "/") ? cur : "");
  if (is_file(full)) {
    snprintf(file, fn, "%s", full);
    snprintf(script, sn, "%s", cur);
    return 1;
  }
  if (is_dir(full) && dir_index(full, cur, file, fn, script, sn)) return 1;
  while (strcmp(cur, "/")) {
    char *s = strrchr(cur, '/');
    if (s == cur) cur[1] = 0;
    else *s = 0;
    size_t cl = strcmp(cur, "/") ? strlen(cur) : 0;
    snprintf(full, sizeof full, "%s%s", docroot, strcmp(cur, "/") ? cur : "");
    int found = 0;
    if (is_file(full)) {
      snprintf(file, fn, "%s", full);
      snprintf(script, sn, "%s", cur);
      found = 1;
    } else if (!has_dot && is_dir(full)) {
      found = dir_index(full, cur, file, fn, script, sn);
    }
    if (found) {
      if (path[cl]) *path_info = strdup(path + cl);
      return 1;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------- a worker: one request, in its own process */

static int client_fd, ctl_fd = -1, reg_fd = -1, client_keep;
static char *out_buf;
static size_t out_len;
static const char *log_method, *log_uri, *log_peer;
static int log_port;

/* on_exit: the script is over (its end, exit() or a fatal error), so the response goes out and the loop learns
 * whether the connection stays open */
static void worker_done(int status, void *arg) {
  (void)arg;
  fflush(stdout);
  int keep = client_keep;
  int64_t code = phprt_http_respond(client_fd, out_buf, out_len, status, &keep);
  if (!keep) shutdown(client_fd, SHUT_WR);
  close(client_fd);
  char k = keep ? 'K' : 'C';
  if (write(ctl_fd, &k, 1) < 0) { /* the loop is gone */
  }
  log_line("%s:%d [%lld]: %s %s", log_peer, log_port, (long long)code, log_method, log_uri);
}

/* the request as the loop sends it: fields, each a 32-bit length, the bytes and a NUL */
static void put_field(Str *m, const char *p, size_t n) {
  uint32_t l = (uint32_t)n;
  str_add(m, (const char *)&l, 4);
  str_add(m, p, n);
  str_add(m, "", 1);
}
static void put_str(Str *m, const char *p) { put_field(m, p ? p : "", p ? strlen(p) : 0); }

static char *get_field(char **cur, char *end, size_t *n) {
  uint32_t l;
  if (end - *cur < 4) _exit(0);
  memcpy(&l, *cur, 4);
  if ((size_t)(end - *cur - 4) < (size_t)l + 1) _exit(0);
  char *p = *cur + 4;
  *cur = p + l + 1;
  if (n) *n = l;
  return p;
}

static int read_full(int fd, void *p, size_t n) {
  char *b = p;
  while (n > 0) {
    ssize_t r = read(fd, b, n);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) return -1;
    b += r;
    n -= (size_t)r;
  }
  return 0;
}

static void close_from(int lo, int hi) {
  if (lo > hi) return;
  if (syscall(SYS_close_range, (unsigned)lo, (unsigned)hi, 0u) != 0)
    for (int fd = lo; fd <= hi && fd < 65536; fd++) close(fd);
}

/* A worker: waits for a request, runs it and exits. Meanwhile a spare it forked waits to be the next worker: told to
 * when this one takes a request, it makes its socket to the loop, gives the loop the other end through REG_FD (the
 * socket all the workers share) and forks its own spare, so no fork is on a request's way, nor in the loop. CTL is
 * the worker's socket to the loop, < 0 for a spare that has to make one. */
static void worker_main(int ctl) {
  int fd = -1, go = -1;
  uint64_t total = 0;
  char *msg = NULL;
  for (;;) {
    signal(SIGCHLD, SIG_IGN);
    if (ctl < 0) {
      int sv[2];
      if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) _exit(0);
      char one = 1, cbuf[CMSG_SPACE(sizeof(int))];
      memset(cbuf, 0, sizeof cbuf);
      struct iovec iov = {.iov_base = &one, .iov_len = 1};
      struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf};
      struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
      cm->cmsg_level = SOL_SOCKET;
      cm->cmsg_type = SCM_RIGHTS;
      cm->cmsg_len = CMSG_LEN(sizeof(int));
      memcpy(CMSG_DATA(cm), &sv[0], sizeof(int));
      if (sendmsg(reg_fd, &mh, MSG_NOSIGNAL) != 1) _exit(0);
      close(sv[0]);
      ctl = sv[1];
    }
    /* nothing of the loop's stays open here: a connection must close when the loop closes it */
    int lo = ctl < reg_fd ? ctl : reg_fd, hi = ctl < reg_fd ? reg_fd : ctl;
    close_from(3, lo - 1);
    close_from(lo + 1, hi - 1);
    close_from(hi + 1, INT_MAX);
    int sp[2];
    go = -1;
    if (pipe2(sp, O_CLOEXEC) == 0) {
      fflush(stderr);
      pid_t spare = fork();
      if (spare == 0) { /* the spare: waits for its turn, then is the worker */
        close(sp[1]);
        close(ctl);
        char b;
        ssize_t r;
        do r = read(sp[0], &b, 1);
        while (r < 0 && errno == EINTR);
        if (r != 1) _exit(0); /* its worker ended without a request */
        close(sp[0]);
        ctl = -1;
        continue;
      }
      close(sp[0]);
      if (spare > 0) go = sp[1];
      else close(sp[1]);
    }
    /* the total length, then the fields; the connection's socket comes with the first bytes */
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct iovec iov = {.iov_base = &total, .iov_len = sizeof total};
    struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf};
    ssize_t r;
    do r = recvmsg(ctl, &mh, MSG_CMSG_CLOEXEC);
    while (r < 0 && errno == EINTR);
    if (r <= 0) _exit(0); /* the server ended, or has workers enough */
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm))
      if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(cm), sizeof fd);
    if (go >= 0) { /* the spare's turn */
      char g = 'g';
      if (write(go, &g, 1) < 0) { /* it is gone: the loop forks one when it has none */
      }
      close(go);
    }
    if (fd < 0 || (r < (ssize_t)sizeof total && read_full(ctl, (char *)&total + r, sizeof total - (size_t)r)))
      _exit(0);
    msg = malloc(total + 1);
    if (!msg || read_full(ctl, msg, total)) _exit(0);
    break;
  }
  ctl_fd = ctl;
  close(reg_fd);
  signal(SIGCHLD, SIG_DFL);
  char *cur = msg, *end = msg + total;
  char *method = get_field(&cur, end, NULL), *uri = get_field(&cur, end, NULL);
  char *proto = get_field(&cur, end, NULL), *peer = get_field(&cur, end, NULL);
  int port = atoi(get_field(&cur, end, NULL));
  client_keep = atoi(get_field(&cur, end, NULL));
  char *file = get_field(&cur, end, NULL), *script = get_field(&cur, end, NULL);
  size_t pin;
  char *path_info = get_field(&cur, end, &pin);
  int has_pi = atoi(get_field(&cur, end, NULL));
  int nh = atoi(get_field(&cur, end, NULL));
  PHttpHeader *hs = calloc((size_t)nh + 1, sizeof *hs);
  for (int i = 0; i < nh; i++) {
    hs[i].name = get_field(&cur, end, NULL);
    hs[i].value = get_field(&cur, end, NULL);
  }
  size_t body_len;
  char *body = get_field(&cur, end, &body_len);
  (void)pin;
  static PHttpReq q;
  q = (PHttpReq){
      .method = method,
      .uri = uri,
      .protocol = proto,
      .headers = hs,
      .nheaders = nh,
      .body = body,
      .body_len = (int64_t)body_len,
      .remote_addr = peer,
      .server_name = server_name,
      .remote_port = port,
      .server_port = server_port,
      .docroot = docroot,
      .script_name = script,
      .script_filename = file,
      .path_info = has_pi ? path_info : NULL,
  };
  log_method = method;
  log_uri = uri;
  log_peer = peer;
  log_port = port;
  client_fd = fd;
  FILE *mem = open_memstream(&out_buf, &out_len);
  if (mem) stdout = mem;
  on_exit(worker_done, NULL);
  /* php -S runs a script in its own directory (relative paths, file_exists('x.php'), are from there) */
  char *dir = strdup(file), *slash = strrchr(dir, '/');
  if (slash) {
    *(slash == dir ? slash + 1 : slash) = 0;
    if (chdir(phprt_fs(dir)) != 0) log_line("chdir %s: %s", dir, strerror(errno));
  }
  free(dir);
  char *av[] = {file, NULL};
  phprt_init_globals(1, av, file);
  phprt_http_begin(&q);
  phprt_run_main(file);
  phprt_shutdown();
  fflush(stdout);
  exit(0);
}

/* ---------------------------------------------------------------- the loop's side of the workers */

typedef struct Worker {
  uv_poll_t poll;
  int ctl;
  Conn *conn;
  struct Worker *next;
} Worker;

static Worker *waiting;
static int nwaiting, pool_size = 4;
static uv_poll_t reg_poll; /* the workers forked by workers say they wait */
static int reg_loop = -1;  /* the loop's end of it; REG_FD is the workers' */
static uv_loop_t *loop;

static Worker *fork_worker(void) {
  int sv[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) return NULL;
  fflush(stderr);
  pid_t pid = fork();
  if (pid == 0) {
    close(sv[0]);
    worker_main(sv[1]);
    _exit(0);
  }
  close(sv[1]);
  if (pid < 0) {
    log_line("fork failed: %s", strerror(errno));
    close(sv[0]);
    return NULL;
  }
  Worker *w = calloc(1, sizeof *w);
  w->ctl = sv[0];
  return w;
}

static void add_waiting(int ctl) {
  if (nwaiting >= 2 * pool_size) { /* more than a burst left: this one ends */
    close(ctl);
    return;
  }
  Worker *w = calloc(1, sizeof *w);
  w->ctl = ctl;
  w->next = waiting;
  waiting = w;
  nwaiting++;
}

static void on_register(uv_poll_t *p, int status, int events) {
  (void)p;
  (void)status;
  (void)events;
  for (;;) {
    char one, cbuf[CMSG_SPACE(sizeof(int))];
    struct iovec iov = {.iov_base = &one, .iov_len = 1};
    struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf};
    ssize_t r = recvmsg(reg_loop, &mh, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) return;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm))
      if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
        int fd;
        memcpy(&fd, CMSG_DATA(cm), sizeof fd);
        add_waiting(fd);
      }
  }
}

static void conn_next(Conn *c);

static void worker_freed(uv_handle_t *h) {
  Worker *w = (Worker *)h;
  close(w->ctl);
  free(w);
}

/* the worker said whether the connection stays open (or died without saying: it does not) */
static void on_worker_done(uv_poll_t *p, int status, int events) {
  (void)status;
  (void)events;
  Worker *w = (Worker *)p;
  char k = 'C';
  ssize_t r = read(w->ctl, &k, 1);
  if (r < 0 && (errno == EAGAIN || errno == EINTR)) return; /* not yet (uv_poll made the socket non-blocking) */
  if (r != 1) k = 'C';
  Conn *c = w->conn;
  uv_poll_stop(p);
  uv_close((uv_handle_t *)p, worker_freed);
  c->busy = 0;
  if (k == 'K') conn_next(c);
  else conn_close(c);
}

static int send_request(Worker *w, int fd, Str *m) {
  uint64_t total = m->n;
  char cbuf[CMSG_SPACE(sizeof(int))];
  memset(cbuf, 0, sizeof cbuf);
  struct iovec iov = {.iov_base = &total, .iov_len = sizeof total};
  struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf};
  struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
  cm->cmsg_level = SOL_SOCKET;
  cm->cmsg_type = SCM_RIGHTS;
  cm->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(cm), &fd, sizeof fd);
  ssize_t r;
  do r = sendmsg(w->ctl, &mh, MSG_NOSIGNAL);
  while (r < 0 && errno == EINTR);
  if (r != (ssize_t)sizeof total) return -1;
  for (size_t off = 0; off < m->n;) {
    ssize_t n = send(w->ctl, m->p + off, m->n - off, MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    off += (size_t)n;
  }
  return 0;
}

static void to_worker(Conn *c, int fd, const char *file, const char *script, const char *path_info) {
  Str m = {0};
  char t[32];
  put_str(&m, http_method_str(c->parser.method));
  put_str(&m, c->url.p ? c->url.p : "/");
  snprintf(t, sizeof t, "HTTP/%d.%d", c->parser.http_major, c->parser.http_minor);
  put_str(&m, t);
  put_str(&m, c->peer);
  snprintf(t, sizeof t, "%d", c->port);
  put_str(&m, t);
  put_str(&m, c->keep ? "1" : "0");
  put_str(&m, file);
  put_str(&m, script);
  put_str(&m, path_info);
  put_str(&m, path_info ? "1" : "0");
  int nh = c->nhdr < 256 ? c->nhdr : 256;
  snprintf(t, sizeof t, "%d", nh);
  put_str(&m, t);
  for (int i = 0; i < nh; i++) {
    put_str(&m, c->names[i].p);
    put_str(&m, c->values[i].p);
  }
  put_field(&m, c->body.p ? c->body.p : "", c->body.n);
  Worker *w = NULL;
  for (int tries = 0; tries < 2 && !w; tries++) {
    if (waiting) {
      w = waiting;
      waiting = w->next;
      nwaiting--;
    } else {
      w = fork_worker();
    }
    if (w && send_request(w, fd, &m)) { /* a worker that died waiting */
      close(w->ctl);
      free(w);
      w = NULL;
    }
  }
  free(m.p);
  if (!w) {
    conn_close(c);
    return;
  }
  w->conn = c;
  c->busy = 1;
  uv_poll_init(loop, &w->poll, w->ctl);
  uv_poll_start(&w->poll, UV_READABLE | UV_DISCONNECT, on_worker_done);
}

/* ---------------------------------------------------------------- connections */

typedef struct {
  uv_write_t req;
  Str out;
} Out;

static void on_written(uv_write_t *req, int status) {
  Out *o = (Out *)req;
  Conn *c = req->data;
  free(o->out.p);
  free(o);
  c->busy = 0;
  if (status < 0 || !c->keep) conn_close(c);
  else conn_next(c);
}

/* a response the loop makes itself (a file, a 404, a 400) */
static void send_out(Conn *c, Str out) {
  Out *o = calloc(1, sizeof *o);
  o->out = out;
  o->req.data = c;
  c->busy = 1;
  uv_buf_t b = uv_buf_init(out.p, (unsigned)out.n);
  if (uv_write(&o->req, (uv_stream_t *)&c->tcp, &b, 1, on_written)) {
    free(out.p);
    free(o);
    conn_close(c);
  }
}

static void on_alloc(uv_handle_t *h, size_t suggested, uv_buf_t *buf) {
  (void)h;
  buf->base = malloc(suggested);
  buf->len = buf->base ? suggested : 0;
}

static void on_read(uv_stream_t *s, ssize_t nread, const uv_buf_t *buf);

/* the complete request: a file the loop sends, or a script for a worker */
static void answer(Conn *c) {
  c->keep = http_should_keep_alive(&c->parser);
  const char *method = http_method_str(c->parser.method);
  const char *uri = c->url.p ? c->url.p : "/";
  /* the path: up to the query, %XX decoded */
  char path[PATH_MAX];
  size_t pn = 0;
  for (const char *u = uri; *u && *u != '?' && *u != '#' && pn + 1 < sizeof path; u++) {
    if (*u == '%' && u[1] && u[2] && isxdigit((unsigned char)u[1]) && isxdigit((unsigned char)u[2])) {
      path[pn++] = (char)(hexv(u[1]) * 16 + hexv(u[2]));
      u += 2;
    } else {
      path[pn++] = *u;
    }
  }
  path[pn] = 0;
  if (pn == 0 || path[0] != '/') snprintf(path, sizeof path, "/");
  char file[PATH_MAX * 2 + 32], script[PATH_MAX + 32];
  char *path_info;
  Str out = {0};
  if (!translate(path, file, sizeof file, script, sizeof script, &path_info)) {
    send_error(&out, c, path, 404, "Not Found", "");
    log_line("%s:%d [404]: %s %s - No such file or directory", c->peer, c->port, method, uri);
    send_out(c, out);
    return;
  }
  size_t fl = strlen(file);
  if (fl < 4 || strcasecmp(file + fl - 4, ".php")) {
    free(path_info);
    send_static(&out, c, file);
    log_line("%s:%d [200]: %s %s", c->peer, c->port, method, uri);
    send_out(c, out);
    return;
  }
  int fd;
  if (uv_fileno((uv_handle_t *)&c->tcp, &fd) != 0) {
    free(path_info);
    conn_close(c);
    return;
  }
  to_worker(c, fd, file, script, path_info);
  free(path_info);
}

/* parse what was read: answer the next complete request, else read on */
static void conn_next(Conn *c) {
  if (c->closing || c->busy) return;
  if (c->done) reset_request(c);
  if (c->in.n > c->in_off) {
    size_t used = http_parser_execute(&c->parser, &settings, c->in.p + c->in_off, c->in.n - c->in_off);
    enum http_errno e = HTTP_PARSER_ERRNO(&c->parser);
    if (e != HPE_OK && e != HPE_PAUSED) {
      static const char bad[] = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
      Str out = {0};
      str_add(&out, bad, sizeof bad - 1);
      c->keep = 0;
      c->in.n = c->in_off = 0;
      send_out(c, out);
      return;
    }
    c->in_off += used;
    if (c->in_off == c->in.n) c->in.n = c->in_off = 0;
  }
  if (c->done) {
    uv_timer_stop(&c->idle);
    if (c->reading) uv_read_stop((uv_stream_t *)&c->tcp);
    c->reading = 0;
    answer(c);
    return;
  }
  if (c->in_off) { /* keep what is left of a request at the start */
    memmove(c->in.p, c->in.p + c->in_off, c->in.n - c->in_off);
    c->in.n -= c->in_off;
    c->in_off = 0;
  }
  if (!c->reading) {
    c->reading = 1;
    uv_read_start((uv_stream_t *)&c->tcp, on_alloc, on_read);
  }
  if (c->url.n == 0 && c->nhdr == 0 && c->in.n == 0) uv_timer_again(&c->idle);
}

static void on_idle_timeout(uv_timer_t *t) { conn_close(t->data); }

static void on_read(uv_stream_t *s, ssize_t nread, const uv_buf_t *buf) {
  Conn *c = s->data;
  if (nread < 0) {
    free(buf->base);
    conn_close(c);
    return;
  }
  if (nread > 0) {
    str_add(&c->in, buf->base, (size_t)nread);
    uv_timer_stop(&c->idle);
  }
  free(buf->base);
  conn_next(c);
}

static void on_connection(uv_stream_t *srv, int status) {
  if (status < 0) return;
  Conn *c = calloc(1, sizeof *c);
  uv_tcp_init(srv->loop, &c->tcp);
  uv_timer_init(srv->loop, &c->idle);
  c->tcp.data = c->idle.data = c;
  c->handles = 2;
  if (uv_accept(srv, (uv_stream_t *)&c->tcp) != 0) {
    conn_close(c);
    return;
  }
  uv_tcp_nodelay(&c->tcp, 1);
  struct sockaddr_storage peer;
  int plen = sizeof peer;
  if (uv_tcp_getpeername(&c->tcp, (struct sockaddr *)&peer, &plen) == 0) {
    if (peer.ss_family == AF_INET6) {
      uv_ip6_name((struct sockaddr_in6 *)&peer, c->peer, sizeof c->peer);
      c->port = ntohs(((struct sockaddr_in6 *)&peer)->sin6_port);
    } else {
      uv_ip4_name((struct sockaddr_in *)&peer, c->peer, sizeof c->peer);
      c->port = ntohs(((struct sockaddr_in *)&peer)->sin_port);
    }
  }
  uv_timer_start(&c->idle, on_idle_timeout, KEEP_ALIVE_MS, KEEP_ALIVE_MS);
  reset_request(c);
  conn_next(c);
}

static int serve(const char *where, const char *root) {
  char host[256];
  const char *colon = strrchr(where, ':');
  if (!colon) {
    fprintf(stderr, "--serve needs HOST:PORT\n");
    return 64;
  }
  snprintf(host, sizeof host, "%.*s", (int)(colon - where), where);
  if (host[0] == '[') { /* [::1]:8080 */
    memmove(host, host + 1, strlen(host));
    char *e = strchr(host, ']');
    if (e) *e = 0;
  }
  server_port = atoi(colon + 1);
  snprintf(server_name, sizeof server_name, "%s", host);
  if (!realpath(phprt_fs(root), docroot)) {
    fprintf(stderr, "Directory %s does not exist.\n", root);
    return 1;
  }
  phprt_fs_back(docroot, sizeof docroot);
  const char *nw = getenv("PHP_CLI_SERVER_WORKERS");
  if (nw && *nw) pool_size = atoi(nw) > 0 ? atoi(nw) : 1;
  signal(SIGCHLD, SIG_IGN); /* the workers are not waited for */
  prctl(PR_SET_CHILD_SUBREAPER, 1); /* nor those forked by workers, whose parent ends first */
  signal(SIGPIPE, SIG_IGN);
  loop = uv_default_loop();
  struct sockaddr_storage addr;
  int rc = strchr(host, ':') ? uv_ip6_addr(host, server_port, (struct sockaddr_in6 *)&addr)
                             : uv_ip4_addr(host, server_port, (struct sockaddr_in *)&addr);
  if (rc) {
    fprintf(stderr, "Invalid address: %s\n", where);
    return 1;
  }
  uv_tcp_init(loop, &server);
  if ((rc = uv_tcp_bind(&server, (const struct sockaddr *)&addr, 0)) ||
      (rc = uv_listen((uv_stream_t *)&server, 128, on_connection))) {
    fprintf(stderr, "Failed to listen on %s (reason: %s)\n", where, uv_strerror(rc));
    return 1;
  }
  log_line("PHP %s Development Server (http://%s) started", PHPRT_PHP_VERSION, where);
  int reg[2];
  if (socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, reg)) {
    fprintf(stderr, "socketpair: %s\n", strerror(errno));
    return 1;
  }
  reg_fd = reg[1];
  for (int i = 0; i < pool_size; i++) {
    Worker *w = fork_worker();
    if (!w) break;
    w->next = waiting;
    waiting = w;
    nwaiting++;
  }
  reg_loop = reg[0];
  uv_poll_init(loop, &reg_poll, reg_loop);
  uv_poll_start(&reg_poll, UV_READABLE, on_register);
  return uv_run(loop, UV_RUN_DEFAULT);
}

int main(int argc, char **argv) {
  phprt_init();
  phprt_run_prelude(php_file_spl);
  phprt_run_prelude(php_file_reflection);
  phprt_run_prelude(php_file_date);
  phprt_run_prelude(php_file_dom);
  phprt_run_prelude(php_file_random);
  phprt_run_prelude(php_file_mysqli);
  phprt_run_prelude(php_file_fileinfo);
  phprt_run_prelude(php_file_gd);
  phprt_run_prelude(php_file_curl);
  phprt_files_init();
  phprt_fs_check(phprt_entry);
  if (argc >= 3 && !strcmp(argv[1], "--serve")) {
    char root[PATH_MAX];
    snprintf(root, sizeof root, "%s", phprt_entry);
    char *s = strrchr(root, '/');
    if (s) *s = 0;
    else snprintf(root, sizeof root, ".");
    if (argc >= 5 && !strcmp(argv[3], "-t")) snprintf(root, sizeof root, "%s", argv[4]);
    return serve(argv[2], root);
  }
  phprt_init_globals(argc, argv, argv[0]);
  phprt_run_main(phprt_entry);
  phprt_shutdown();
  fflush(stdout);
  return 0;
}
