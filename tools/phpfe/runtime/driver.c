/* The entry point of a program lowered by the PHP front end (tools/phpfe): registers the compiled files
 * (phprt_files_init, written by scripts/php-build.sh) after the classes written in PHP (runtime/spl.php,
 * runtime/reflection.php, runtime/date.php), fills the CLI's global variables, runs the entry file
 * (phprt_entry) and exits with status 0, as the CLI does when the script ends without exit(). An uncaught exception
 * ends the program from the runtime (status 255).
 *
 * `prog --serve HOST:PORT [-t DOCROOT]` serves HTTP as php's built-in server (php -S HOST:PORT -t DOCROOT) does: a
 * libuv loop accepts the connections and reads each request with http_parser; a complete request is answered by a
 * process forked from the loop, which runs the compiled script the path names (DOCROOT/index.php when none) with the
 * request's superglobals (phprt_http.inc) and writes the response when it ends. Other files under DOCROOT are sent as
 * they are. DOCROOT defaults to the entry file's directory. */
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
#include <sys/socket.h>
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
  http_parser parser;
  Str url, body;
  Str *names, *values;
  int nhdr, caphdr;
  int in_value; /* the last header callback was a value */
  int done;
} Conn;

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

static void free_conn(uv_handle_t *h) {
  Conn *c = (Conn *)h;
  free(c->url.p);
  free(c->body.p);
  for (int i = 0; i < c->nhdr; i++) {
    free(c->names[i].p);
    free(c->values[i].p);
  }
  free(c->names);
  free(c->values);
  free(c);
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
  str_adds(o, "\r\nConnection: close\r\n");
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

static void send_error(int fd, Conn *c, const char *path, int code, const char *reason, const char *text) {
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
  write_all(fd, o.p, o.n);
  free(o.p);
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

static void send_static(int fd, Conn *c, const char *file) {
  FILE *f = fopen(file, "rb");
  if (!f) {
    send_error(fd, c, file, 403, "Forbidden", "");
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
  write_all(fd, o.p, o.n);
  free(o.p);
  free(body.p);
}

static int is_file(const char *p) {
  struct stat st;
  return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}
static int is_dir(const char *p) {
  struct stat st;
  return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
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

static int client_fd;
static char *out_buf;
static size_t out_len;
static Conn *cur_conn;
static char req_uri[8192];
static char peer_addr[64];
static int peer_port;

/* on_exit: the script is over (its end, exit() or a fatal error), so the response goes out */
static void child_done(int status, void *arg) {
  (void)arg;
  fflush(stdout);
  int64_t code = phprt_http_respond(client_fd, out_buf, out_len, status);
  shutdown(client_fd, SHUT_WR);
  close(client_fd);
  log_line("%s:%d [%lld]: %s %s", peer_addr, peer_port, (long long)code, http_method_str(cur_conn->parser.method), req_uri);
}

/* in the forked process: one request */
static void run_request(Conn *c, int fd) {
  signal(SIGCHLD, SIG_DFL);
  int fl = fcntl(fd, F_GETFL);
  fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
  int sfd;
  if (uv_fileno((uv_handle_t *)&server, &sfd) == 0) close(sfd);
  struct sockaddr_storage peer;
  int plen = sizeof peer;
  char raddr[64] = "";
  int rport = 0;
  if (uv_tcp_getpeername(&c->tcp, (struct sockaddr *)&peer, &plen) == 0) {
    if (peer.ss_family == AF_INET6) {
      uv_ip6_name((struct sockaddr_in6 *)&peer, raddr, sizeof raddr);
      rport = ntohs(((struct sockaddr_in6 *)&peer)->sin6_port);
    } else {
      uv_ip4_name((struct sockaddr_in *)&peer, raddr, sizeof raddr);
      rport = ntohs(((struct sockaddr_in *)&peer)->sin_port);
    }
  }
  snprintf(peer_addr, sizeof peer_addr, "%s", raddr);
  peer_port = rport;
  snprintf(req_uri, sizeof req_uri, "%s", c->url.p ? c->url.p : "/");
  cur_conn = c;
  /* the path: up to the query, %XX decoded */
  char path[PATH_MAX];
  size_t pn = 0;
  for (const char *u = req_uri; *u && *u != '?' && *u != '#' && pn + 1 < sizeof path; u++) {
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
  if (!translate(path, file, sizeof file, script, sizeof script, &path_info)) {
    send_error(fd, c, path, 404, "Not Found", "");
    log_line("%s:%d [404]: %s %s - No such file or directory", raddr, rport, http_method_str(c->parser.method),
             req_uri);
    _exit(0);
  }
  size_t fl2 = strlen(file);
  if (fl2 < 4 || strcasecmp(file + fl2 - 4, ".php")) {
    send_static(fd, c, file);
    log_line("%s:%d [200]: %s %s", raddr, rport, http_method_str(c->parser.method), req_uri);
    _exit(0);
  }
  static PHttpHeader hs[256];
  int nh = c->nhdr < 256 ? c->nhdr : 256;
  for (int i = 0; i < nh; i++) hs[i] = (PHttpHeader){c->names[i].p, c->values[i].p};
  static char proto[32];
  snprintf(proto, sizeof proto, "HTTP/%d.%d", c->parser.http_major, c->parser.http_minor);
  static char rhost[64];
  snprintf(rhost, sizeof rhost, "%s", raddr);
  PHttpReq q = {
      .method = http_method_str(c->parser.method),
      .uri = req_uri,
      .protocol = proto,
      .headers = hs,
      .nheaders = nh,
      .body = c->body.p ? c->body.p : "",
      .body_len = (int64_t)c->body.n,
      .remote_addr = rhost,
      .server_name = server_name,
      .remote_port = rport,
      .server_port = server_port,
      .docroot = docroot,
      .script_name = script,
      .script_filename = file,
      .path_info = path_info,
  };
  static PHttpReq kept;
  kept = q;
  client_fd = fd;
  FILE *mem = open_memstream(&out_buf, &out_len);
  if (mem) stdout = mem;
  on_exit(child_done, NULL);
  char *av[] = {file, NULL};
  phprt_init_globals(1, av, file);
  phprt_http_begin(&kept);
  phprt_run_main(file);
  phprt_shutdown();
  fflush(stdout);
  exit(0);
}

static void on_alloc(uv_handle_t *h, size_t suggested, uv_buf_t *buf) {
  (void)h;
  buf->base = malloc(suggested);
  buf->len = buf->base ? suggested : 0;
}

static void on_read(uv_stream_t *s, ssize_t nread, const uv_buf_t *buf) {
  Conn *c = (Conn *)s;
  if (nread < 0) {
    free(buf->base);
    uv_close((uv_handle_t *)s, free_conn);
    return;
  }
  if (nread > 0 && !c->done) {
    size_t used = http_parser_execute(&c->parser, &settings, buf->base, (size_t)nread);
    enum http_errno e = HTTP_PARSER_ERRNO(&c->parser);
    if (e != HPE_OK && e != HPE_PAUSED) {
      (void)used;
      free(buf->base);
      int fd;
      if (uv_fileno((uv_handle_t *)s, &fd) == 0) {
        static const char bad[] = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        write_all(fd, bad, sizeof bad - 1);
      }
      uv_close((uv_handle_t *)s, free_conn);
      return;
    }
  }
  free(buf->base);
  if (!c->done) return;
  uv_read_stop(s);
  int fd;
  if (uv_fileno((uv_handle_t *)s, &fd) != 0) {
    uv_close((uv_handle_t *)s, free_conn);
    return;
  }
  pid_t pid = fork();
  if (pid == 0) {
    run_request(c, fd);
    _exit(0);
  }
  if (pid < 0) log_line("fork failed: %s", strerror(errno));
  uv_close((uv_handle_t *)s, free_conn);
}

static void on_connection(uv_stream_t *srv, int status) {
  if (status < 0) return;
  Conn *c = calloc(1, sizeof *c);
  uv_tcp_init(srv->loop, &c->tcp);
  if (uv_accept(srv, (uv_stream_t *)&c->tcp) != 0) {
    uv_close((uv_handle_t *)&c->tcp, free_conn);
    return;
  }
  http_parser_init(&c->parser, HTTP_REQUEST);
  c->parser.data = c;
  uv_read_start((uv_stream_t *)&c->tcp, on_alloc, on_read);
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
  if (!realpath(root, docroot)) {
    fprintf(stderr, "Directory %s does not exist.\n", root);
    return 1;
  }
  signal(SIGCHLD, SIG_IGN); /* the request processes are not waited for */
  signal(SIGPIPE, SIG_IGN);
  uv_loop_t *loop = uv_default_loop();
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
  return uv_run(loop, UV_RUN_DEFAULT);
}

int main(int argc, char **argv) {
  phprt_init();
  phprt_run_prelude(php_file_spl);
  phprt_run_prelude(php_file_reflection);
  phprt_run_prelude(php_file_date);
  phprt_run_prelude(php_file_dom);
  phprt_run_prelude(php_file_random);
  phprt_files_init();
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
