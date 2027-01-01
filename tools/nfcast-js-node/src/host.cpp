// Spike host on libuv: runs an entry (CommonJS or ESM) on nfcast-js through prelude.js, with file I/O (uv_fs_*), timers
// (uv_timer_*) and the loop (uv_run). Completions call back into JavaScript through S.call; JavaScript keeps the callbacks.
#include <uv.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/random.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <openssl/x509.h>
#include <algorithm>
#include <dlfcn.h>
#include <http_parser.h>
#include <cstring>
#include <pwd.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include "nfcast_js.hpp"
using namespace nfcast::js;
namespace fs = std::filesystem;

static uv_loop_t* L = nullptr;
static State* G = nullptr;
static int g_exit = -1;  // set by a fatal error; -1 while none

static bool slurp(const std::string& p, std::string& out) {
  std::ifstream in(p, std::ios::binary); if (!in) return false;
  std::stringstream ss; ss << in.rdbuf(); out = ss.str(); return true;
}
static double num(State& S, Value v) { double d = 0; S.to_number(v, &d); return d; }
static void fatal(const Result& r) {
  std::fprintf(stderr, "uncaught %s: %s\n%s", r.exc_type.c_str(), r.message.c_str(), r.stack.c_str());
  g_exit = 1; uv_stop(L);
}
static void write_fd(int fd, std::string_view s) {
  size_t off = 0;
  while (off < s.size()) {
    uv_fs_t r; uv_buf_t b = uv_buf_init(const_cast<char*>(s.data() + off), (unsigned)(s.size() - off));
    int n = uv_fs_write(L, &r, fd, &b, 1, -1, nullptr);
    uv_fs_req_cleanup(&r);
    if (n <= 0) break;
    off += (size_t)n;
  }
}
// The bytes of a string (UTF-8) or of an ArrayBuffer / typed array view.
static bool bytes_of(State& S, Value v, std::string& out) {
  if (S.kind(v) == Kind::String) { out = S.str_utf8(v); return true; }
  std::size_t n = 0;
  std::uint8_t* p = S.buffer_bytes(v, &n);
  if (!p) return false;
  out.assign(reinterpret_cast<const char*>(p), n);
  return true;
}
// Node-style error object: {code, errno, syscall, path, message}.
// ---- zlib through dlopen, as scripts/nfld-codec.c does: z_stream has zlib's fixed layout, so no header is needed ----
struct ZS {
  const unsigned char* next_in; unsigned avail_in; unsigned long total_in;
  unsigned char* next_out; unsigned avail_out; unsigned long total_out;
  const char* msg; void* state; void* zalloc; void* zfree; void* opaque;
  int data_type; unsigned long adler; unsigned long reserved;
};
static void* zh = nullptr;
static bool zlib_tried = false;
static int (*z_deflateInit2)(ZS*, int, int, int, int, int, const char*, int);
static int (*z_deflate)(ZS*, int);
static int (*z_deflateEnd)(ZS*);
static int (*z_inflateInit2)(ZS*, int, const char*, int);
static int (*z_inflate)(ZS*, int);
static int (*z_inflateEnd)(ZS*);
static const char* (*z_version)(void);
static bool zlib_load() {
  if (zlib_tried) return zh != nullptr;
  zlib_tried = true;
  zh = dlopen("libz.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!zh) zh = dlopen("libz.so", RTLD_NOW | RTLD_LOCAL);
  if (!zh) return false;
  *(void**)&z_deflateInit2 = dlsym(zh, "deflateInit2_");
  *(void**)&z_deflate = dlsym(zh, "deflate");
  *(void**)&z_deflateEnd = dlsym(zh, "deflateEnd");
  *(void**)&z_inflateInit2 = dlsym(zh, "inflateInit2_");
  *(void**)&z_inflate = dlsym(zh, "inflate");
  *(void**)&z_inflateEnd = dlsym(zh, "inflateEnd");
  *(void**)&z_version = dlsym(zh, "zlibVersion");
  if (!z_deflateInit2 || !z_deflate || !z_deflateEnd || !z_inflateInit2 || !z_inflate || !z_inflateEnd || !z_version) { zh = nullptr; return false; }
  return true;
}
// ---- http_parser request reader, linked as phpfe's driver.c does ----
struct HttpReq {
  std::string url, method, error;
  std::vector<std::pair<std::string, std::string>> headers;
  bool in_value = false, headers_done = false;
  int major = 0, minor = 0; size_t consumed = 0;
};
static std::string json_str(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"') o += "\\\"";
    else if (c == '\\') o += "\\\\";
    else if (c == '\n') o += "\\n";
    else if (c == '\r') o += "\\r";
    else if (c == '\t') o += "\\t";
    else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += (char)c;
  }
  return o + "\"";
}
// ---- child processes over libuv (uv_spawn). Asynchronous children report through globalThis.__childEvent(id, type, a, b):
// "data" (fd, bytes), "end" (fd), "exit" (status, signal). spawnSync runs its own loop so that the main loop is not re-entered.
static std::vector<std::string> split_nul(const std::string& s) {
  std::vector<std::string> v;
  if (s.empty()) return v;
  size_t i = 0;
  for (;;) {
    size_t j = s.find('\0', i);
    if (j == std::string::npos) { v.push_back(s.substr(i)); break; }
    v.push_back(s.substr(i, j - i));
    i = j + 1;
  }
  return v;
}
struct Proc;
struct ChildPipe { uv_pipe_t h; Proc* p; int fd; bool open; };
struct Proc { int id = 0; uv_process_t proc; ChildPipe pipes[3]; int handles = 0; };
static std::map<int, Proc*> g_procs;
static int g_nextProc = 1;
static void child_release(Proc* p) { if (--p->handles == 0) { g_procs.erase(p->id); delete p; } }
static void child_pipe_closed(uv_handle_t* h) { child_release(((ChildPipe*)h->data)->p); }
static void child_proc_closed(uv_handle_t* h) { child_release((Proc*)h->data); }
static void child_emit(int id, const char* type, Value a, Value b) {
  State& S = *G;
  Ref ra(S, a), rb(S, b);
  Value fn = S.get_global("__childEvent");
  std::vector<Value> args = {Value::number(id), S.str(type), ra.get(), rb.get()};
  Result res = S.call(fn, Value(), args);
  if (res.status == Result::Error) fatal(res);
}
static void child_alloc(uv_handle_t*, size_t n, uv_buf_t* b) { b->base = (char*)std::malloc(n); b->len = n; }
static void child_read(uv_stream_t* s, ssize_t n, const uv_buf_t* b) {
  ChildPipe* cp = (ChildPipe*)s->data;
  Proc* p = cp->p;
  if (n > 0) {
    child_emit(p->id, "data", Value::number(cp->fd), G->array_buffer(b->base, (size_t)n));
  } else if (n < 0) {
    uv_read_stop(s);
    cp->open = false;
    child_emit(p->id, "end", Value::number(cp->fd), Value());
    uv_close((uv_handle_t*)s, child_pipe_closed);
  }
  std::free(b->base);
}
static void child_exit(uv_process_t* h, int64_t status, int sig) {
  Proc* p = (Proc*)h->data;
  child_emit(p->id, "exit", Value::number((double)status), Value::number(sig));
  uv_close((uv_handle_t*)h, child_proc_closed);
}
struct WReq { uv_write_t w; uv_buf_t buf; std::string data; };
static void child_write_done(uv_write_t* w, int) { delete (WReq*)w; }
struct SReq { uv_shutdown_t s; };
static void child_shutdown_done(uv_shutdown_t* s, int) { uv_close((uv_handle_t*)s->handle, child_pipe_closed); delete (SReq*)s; }
// spawnSync: a loop of its own, so that a synchronous child inside a callback does not re-enter the main loop.
struct SyncCtx { uv_loop_t loop; uv_pipe_t pipes[3]; bool open[3] = {false, false, false}; std::string out[3];
  uv_process_t proc; bool exited = false; int64_t status = 0; int sig = 0; int handles = 0; };
static void sync_closed(uv_handle_t* h) { ((SyncCtx*)h->data)->handles--; }
static void sync_read(uv_stream_t* s, ssize_t n, const uv_buf_t* b) {
  SyncCtx* c = (SyncCtx*)s->data;
  int fd = (int)((uv_pipe_t*)s - c->pipes);
  if (n > 0) c->out[fd].append(b->base, (size_t)n);
  else if (n < 0) { uv_read_stop(s); c->open[fd] = false; uv_close((uv_handle_t*)s, sync_closed); }
  std::free(b->base);
}
static void sync_exit(uv_process_t* h, int64_t status, int sig) {
  SyncCtx* c = (SyncCtx*)h->data;
  c->exited = true; c->status = status; c->sig = sig;
  uv_close((uv_handle_t*)h, sync_closed);
}
static void sync_shutdown_done(uv_shutdown_t* s, int) { uv_close((uv_handle_t*)s->handle, sync_closed); delete (SReq*)s; }
// ---- TCP sockets over libuv; events go to globalThis.__netEvent(id, type, a, b): "accept" (childId), "connect",
// "data" (bytes), "end", "error" (message), "closed". IPv4 literals and localhost only.
struct NetSock { int id = 0; uv_tcp_t h; bool open = true; };
static std::map<int, NetSock*> g_socks;
static int g_nextSock = 1;
static void net_release_cb(uv_handle_t* h) { NetSock* s = (NetSock*)h->data; g_socks.erase(s->id); delete s; }
static void net_emit(int id, const char* type, Value a, Value b) {
  State& S = *G;
  Ref ra(S, a), rb(S, b);
  Value fn = S.get_global("__netEvent");
  std::vector<Value> args = {Value::number(id), S.str(type), ra.get(), rb.get()};
  Result res = S.call(fn, Value(), args);
  if (res.status == Result::Error) fatal(res);
}
static NetSock* net_new() { NetSock* s = new NetSock(); s->id = g_nextSock++; uv_tcp_init(L, &s->h); s->h.data = s; g_socks[s->id] = s; return s; }
// ---- stdin: fd 0 read with the libuv handle that fits it (tty or pipe stream; a file read with uv_fs_read).
// Events go to globalThis.__stdinEvent(type, bytes): "data", "end", "error" (message).
static uv_tty_t g_stdinTty;
static uv_pipe_t g_stdinPipe;
static int g_stdinKind = 0;  // 0 none, 1 tty, 2 pipe, 3 file
static uv_fs_t g_stdinFsReq;
static int64_t g_stdinOffset = 0;
static void stdin_emit(const char* type, Value b, const std::string& err) {
  State& S = *G;
  Ref rb(S, b);
  Value fn = S.get_global("__stdinEvent");
  std::vector<Value> args = {S.str(type), rb.get(), S.str(err)};
  Result res = S.call(fn, Value(), args);
  if (res.status == Result::Error) fatal(res);
}
static void stdin_stream_read(uv_stream_t* st, ssize_t n, const uv_buf_t* b) {
  if (n > 0) stdin_emit("data", G->array_buffer(b->base, (size_t)n), "");
  else if (n == UV_EOF) { uv_read_stop(st); stdin_emit("end", Value(), ""); }
  else if (n < 0) { uv_read_stop(st); stdin_emit("error", Value(), uv_err_name((int)n)); }
  std::free(b->base);
}
static void stdin_fs_next();
static void stdin_fs_done(uv_fs_t* req) {
  ssize_t n = uv_fs_get_result(req);
  uv_fs_req_cleanup(req);
  if (n > 0) {
    // the buffer is freed with the chunk once it is copied into JavaScript
    std::vector<char>* chunk = (std::vector<char>*)req->data;
    chunk->resize((size_t)n);
    g_stdinOffset += n;
    stdin_emit("data", G->array_buffer(chunk->data(), chunk->size()), "");
    delete chunk;
    stdin_fs_next();
  } else if (n == 0) {
    stdin_emit("end", Value(), "");
  } else {
    stdin_emit("error", Value(), uv_err_name((int)n));
  }
}
static void stdin_fs_next() {
  std::vector<char>* chunk = new std::vector<char>(16384);
  uv_buf_t buf = uv_buf_init(chunk->data(), chunk->size());
  g_stdinFsReq.data = chunk;
  uv_fs_read(L, &g_stdinFsReq, 0, &buf, 1, g_stdinOffset, stdin_fs_done);
}
// ---- dns (see the __dnsLookup native)
struct DnsReq { uv_getaddrinfo_t req; int id = 0; };
static std::map<int, DnsReq*> g_dns;
static void dns_done(uv_getaddrinfo_t* r, int status, addrinfo* res) {
  DnsReq* d = (DnsReq*)r->data;
  int id = d->id;
  std::string list = "[";
  bool first = true;
  if (status == 0) {
    for (addrinfo* p = res; p; p = p->ai_next) {
      char buf[64] = {0};
      int fam = 0;
      if (p->ai_family == AF_INET) { fam = 4; uv_inet_ntop(AF_INET, &((sockaddr_in*)p->ai_addr)->sin_addr, buf, sizeof buf); }
      else if (p->ai_family == AF_INET6) { fam = 6; uv_inet_ntop(AF_INET6, &((sockaddr_in6*)p->ai_addr)->sin6_addr, buf, sizeof buf); }
      else continue;
      if (!first) list += ",";
      first = false;
      list += "[" + json_str(buf) + "," + std::to_string(fam) + "]";
    }
    uv_freeaddrinfo(res);
  }
  list += "]";
  g_dns.erase(id);
  delete d;
  State& S = *G;
  Value fn = S.get_global("__dnsDone");
  // Node reports a name that does not resolve as ENOTFOUND; the other getaddrinfo errors keep their names
  Value errName = S.str(status == 0 ? "" : status == UV_EAI_NONAME ? "ENOTFOUND" : uv_err_name(status));
  Ref re(S, errName);
  std::vector<Value> args = {Value::number(id), re.get(), S.str(list)};
  Result out = S.call(fn, Value(), args);
  if (out.status == Result::Error) fatal(out);
}
// ---- TLS over a TCP socket: OpenSSL with memory BIOs. The ciphertext moves through the socket's libuv writes; the
// prelude feeds received bytes in (__tlsFeed) and gets plaintext back by the __tlsEvent callback.
struct TlsConn { int id = 0; int sock = 0; SSL* ssl = nullptr; SSL_CTX* ctx = nullptr; bool secure = false, server = false, dead = false, busy = false; };
static std::map<int, TlsConn*> g_tls;
static int g_nextTls = 1;
static TlsConn* tls_find(int id) { auto it = g_tls.find(id); return it == g_tls.end() || it->second->dead ? nullptr : it->second; }
static std::string tls_code_for(long v) {
  switch (v) {
    case X509_V_OK: return "";
    case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT: return "DEPTH_ZERO_SELF_SIGNED_CERT";
    case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN: return "SELF_SIGNED_CERT_IN_CHAIN";
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY: return "UNABLE_TO_GET_ISSUER_CERT_LOCALLY";
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT: return "UNABLE_TO_GET_ISSUER_CERT";
    case X509_V_ERR_HOSTNAME_MISMATCH: return "ERR_TLS_CERT_ALTNAME_INVALID";
    case X509_V_ERR_IP_ADDRESS_MISMATCH: return "ERR_TLS_CERT_ALTNAME_INVALID";
    case X509_V_ERR_CERT_HAS_EXPIRED: return "CERT_HAS_EXPIRED";
    case X509_V_ERR_CERT_NOT_YET_VALID: return "CERT_NOT_YET_VALID";
    default: return "CERT_VERIFICATION_FAILED";
  }
}
static std::string tls_error_text() {
  unsigned long e = ERR_get_error();
  char buf[256] = {0};
  if (e) ERR_error_string_n(e, buf, sizeof buf);
  ERR_clear_error();
  return e ? std::string(buf) : std::string("TLS error");
}
static void tls_emit(int id, const char* type, Value a, Value b) {
  State& S = *G;
  Ref ra(S, a), rb(S, b);
  Value fn = S.get_global("__tlsEvent");
  std::vector<Value> args = {Value::number(id), S.str(type), ra.get(), rb.get()};
  Result res = S.call(fn, Value(), args);
  if (res.status == Result::Error) fatal(res);
}
static void net_write_raw(int sock, const std::string& data) {
  auto it = g_socks.find(sock);
  if (it == g_socks.end() || !it->second->open || data.empty()) return;
  WReq* r = new WReq();
  r->data = data;
  r->buf = uv_buf_init(&r->data[0], r->data.size());
  uv_write(&r->w, (uv_stream_t*)&it->second->h, &r->buf, 1, child_write_done);
}
static void tls_flush(TlsConn* t) {
  std::string out;
  char buf[16384];
  for (;;) {
    int n = BIO_read(SSL_get_wbio(t->ssl), buf, sizeof buf);
    if (n <= 0) break;
    out.append(buf, (size_t)n);
  }
  net_write_raw(t->sock, out);
}
// Reads what the handshake or the records have for the application, and sends what they produced.
static void tls_pump(TlsConn* t) {
  t->busy = true;
  int id = t->id;
  if (!t->secure) {
    int r = SSL_do_handshake(t->ssl);
    if (r == 1) {
      t->secure = true;
      tls_flush(t);
      if (!tls_find(id)) { t->busy = false; return; }
      tls_emit(id, "secure", Value(), Value());
    } else {
      int e = SSL_get_error(t->ssl, r);
      tls_flush(t);
      if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) {
        long v = SSL_get_verify_result(t->ssl);
        std::string code = v != X509_V_OK ? tls_code_for(v) : std::string("EPROTO");
        std::string msg = v != X509_V_OK ? std::string(X509_verify_cert_error_string(v)) : tls_error_text();
        if (tls_find(id)) tls_emit(id, "error", G->str(msg), G->str(code));
      }
      t->busy = false;
      return;
    }
  }
  for (;;) {
    char buf[16384];
    int n = SSL_read(t->ssl, buf, sizeof buf);
    if (n > 0) {
      if (!tls_find(id)) break;
      tls_emit(id, "data", G->array_buffer(buf, (size_t)n), Value());
      if (!tls_find(id)) break;
      continue;
    }
    int e = SSL_get_error(t->ssl, n);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) break;
    if (e == SSL_ERROR_ZERO_RETURN) { if (tls_find(id)) tls_emit(id, "end", Value(), Value()); }
    else if (tls_find(id)) tls_emit(id, "error", G->str(tls_error_text()), G->str("EPROTO"));
    break;
  }
  if (tls_find(id)) tls_flush(t);
  t->busy = false;
  if (t->dead) { g_tls.erase(id); SSL_free(t->ssl); SSL_CTX_free(t->ctx); delete t; }
}
// PEM text into an X509 store or a certificate chain: every certificate in it.
static bool tls_load_certs(const std::string& pem, std::vector<X509*>& out) {
  BIO* b = BIO_new_mem_buf(pem.data(), (int)pem.size());
  if (!b) return false;
  for (;;) {
    X509* x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
    if (!x) break;
    out.push_back(x);
  }
  BIO_free(b);
  ERR_clear_error();
  return !out.empty();
}
static bool looks_like_ip(const std::string& h) {
  unsigned char buf[16];
  return uv_inet_pton(AF_INET, h.c_str(), buf) == 0 || uv_inet_pton(AF_INET6, h.c_str(), buf) == 0;
}
static void net_close_sock(NetSock* s) { if (!s->open) return; s->open = false; uv_close((uv_handle_t*)&s->h, net_release_cb); }
static void net_read(uv_stream_t* st, ssize_t n, const uv_buf_t* b) {
  NetSock* s = (NetSock*)st->data;
  if (n > 0) {
    net_emit(s->id, "data", G->array_buffer(b->base, (size_t)n), Value());
  } else if (n == UV_EOF) {
    uv_read_stop(st);
    net_emit(s->id, "end", Value(), Value());
  } else if (n < 0) {
    uv_read_stop(st);
    net_emit(s->id, "error", G->str(uv_err_name((int)n)), Value());
    net_close_sock(s);
  }
  std::free(b->base);
}
static void net_connect_cb(uv_connect_t* req, int status) {
  NetSock* s = (NetSock*)req->handle->data;
  delete req;
  if (!s->open) return;
  if (status < 0) {
    net_emit(s->id, "error", G->str(uv_err_name(status)), Value());
    net_close_sock(s);
    return;
  }
  uv_read_start((uv_stream_t*)&s->h, child_alloc, net_read);
  net_emit(s->id, "connect", Value(), Value());
}
static void net_accept_cb(uv_stream_t* server, int status) {
  NetSock* srv = (NetSock*)server->data;
  if (status < 0) { net_emit(srv->id, "error", G->str(uv_err_name(status)), Value()); return; }
  NetSock* c = net_new();
  if (uv_accept(server, (uv_stream_t*)&c->h) != 0) { net_close_sock(c); return; }
  uv_read_start((uv_stream_t*)&c->h, child_alloc, net_read);
  net_emit(srv->id, "accept", Value::number(c->id), Value());
}
static bool net_addr(const std::string& host, int port, sockaddr_in* out) {
  std::string h = host.empty() || host == "localhost" ? "127.0.0.1" : host;
  return uv_ip4_addr(h.c_str(), port, out) == 0;
}
struct HttpStream {
  http_parser p; int id = 0; bool response = false, in_value = false;
  std::string url, status, method; std::vector<std::pair<std::string, std::string>> headers;
};
static std::map<int, HttpStream*> g_http;
static int g_nextHttp = 1;
static void http_emit(int id, const char* type, Value a, Value b) {
  State& S = *G;
  Ref ra(S, a), rb(S, b);
  Value fn = S.get_global("__httpEvent");
  std::vector<Value> args = {Value::number(id), S.str(type), ra.get(), rb.get()};
  Result res = S.call(fn, Value(), args);
  if (res.status == Result::Error) fatal(res);
}
static Value err_obj(State& S, int code, const std::string& syscall, const std::string& path) {
  std::string name = uv_err_name(code), text = name + ": " + uv_strerror(code) + ", " + syscall;
  if (!path.empty()) text += " '" + path + "'";
  Value o = S.object();
  S.define(o, "code", S.str(name));
  S.define(o, "errno", Value::number(code));
  S.define(o, "syscall", S.str(syscall));
  S.define(o, "path", S.str(path));
  S.define(o, "message", S.str(text));
  return o;
}

// ---- async file operations ----
enum Kind_ { K_STAT, K_READ, K_WRITE, K_READDIR, K_MKDIR, K_UNLINK, K_RMDIR, K_RENAME, K_REALPATH };
struct Op {
  int id = 0;
  Kind_ kind = K_STAT;
  bool asText = false;
  std::string a, b, syscall, data;  // paths; read result or write payload
  std::vector<std::string> names;
  double st[4] = {0, 0, 0, 0};      // isFile, isDirectory, size, mtimeMs
  size_t filled = 0, written = 0;
  int fd = -1, err = 0;
  uv_fs_t req;
};

static void deliver(int id, int err_code, Value err_obj_v, Value result_v, bool hasErr) {
  State& S = *G;
  Ref e(S, err_obj_v), r(S, result_v);
  Value fn = S.get_global("__ioDone");
  std::vector<Value> args = {Value::number(id), hasErr ? e.get() : Value(), r.get()};
  (void)err_code;
  Result res = S.call(fn, Value(), args);
  if (res.status == Result::Error) fatal(res);
}

static void finish(Op* op, int err) {
  State& S = *G;
  int id = op->id;
  if (err < 0) {
    Value e = err_obj(S, err, op->syscall, op->a);
    delete op;
    deliver(id, err, e, Value(), true);
    return;
  }
  Value res;
  switch (op->kind) {
    case K_STAT: {
      std::vector<Value> v = {Value::boolean(op->st[0] != 0), Value::boolean(op->st[1] != 0),
                              Value::number(op->st[2]), Value::number(op->st[3])};
      res = S.array(v);
      break;
    }
    case K_REALPATH: res = S.str(op->data); break;
    case K_READ:
      res = op->asText ? S.str(op->data) : S.array_buffer(op->data.data(), op->data.size());
      break;
    case K_READDIR: {
      std::vector<Value> v;
      for (auto& n : op->names) v.push_back(S.str(n));
      res = S.array(v);
      break;
    }
    default: break;
  }
  delete op;
  deliver(id, 0, Value(), res, false);
}

// read: open, read chunks until EOF, close
static void read_close(Op* op, int err);
static void read_chunk(Op* op) {
  op->data.resize(op->filled + 65536);
  uv_buf_t b = uv_buf_init(&op->data[op->filled], 65536);
  int rc = uv_fs_read(L, &op->req, op->fd, &b, 1, -1, [](uv_fs_t* req) {
    Op* op = (Op*)req->data;
    int r = (int)req->result;
    uv_fs_req_cleanup(req);
    if (r < 0) return read_close(op, r);
    if (r == 0) { op->data.resize(op->filled); return read_close(op, 0); }
    op->filled += (size_t)r;
    op->data.resize(op->filled);
    read_chunk(op);
  });
  if (rc < 0) read_close(op, rc);
}
static void read_close(Op* op, int err) {
  if (op->fd < 0) return finish(op, err);
  op->err = err;
  int fd = op->fd; op->fd = -1;
  op->syscall = "close";
  int rc = uv_fs_close(L, &op->req, fd, [](uv_fs_t* req) {
    Op* op = (Op*)req->data;
    int r = (int)req->result;
    uv_fs_req_cleanup(req);
    finish(op, op->err ? op->err : (r < 0 ? r : 0));
  });
  if (rc < 0) finish(op, rc);
}

// write: open (truncate), write everything, close
static void write_close(Op* op, int err);
static void write_chunk(Op* op) {
  uv_buf_t b = uv_buf_init(&op->data[op->written], (unsigned)(op->data.size() - op->written));
  int rc = uv_fs_write(L, &op->req, op->fd, &b, 1, -1, [](uv_fs_t* req) {
    Op* op = (Op*)req->data;
    int r = (int)req->result;
    uv_fs_req_cleanup(req);
    if (r < 0) return write_close(op, r);
    op->written += (size_t)r;
    if (op->written < op->data.size() && r > 0) write_chunk(op);
    else write_close(op, 0);
  });
  if (rc < 0) write_close(op, rc);
}
static void write_close(Op* op, int err) {
  if (op->fd < 0) return finish(op, err);
  op->err = err;
  int fd = op->fd; op->fd = -1;
  op->syscall = "close";
  int rc = uv_fs_close(L, &op->req, fd, [](uv_fs_t* req) {
    Op* op = (Op*)req->data;
    int r = (int)req->result;
    uv_fs_req_cleanup(req);
    finish(op, op->err ? op->err : (r < 0 ? r : 0));
  });
  if (rc < 0) finish(op, rc);
}

static void simple_cb(uv_fs_t* req) {
  Op* op = (Op*)req->data;
  int r = (int)req->result;
  uv_fs_req_cleanup(req);
  finish(op, r < 0 ? r : 0);
}

static void start(Op* op) {
  op->req.data = op;
  int rc = 0;
  switch (op->kind) {
    case K_STAT:
      op->syscall = "stat";
      rc = uv_fs_stat(L, &op->req, op->a.c_str(), [](uv_fs_t* req) {
        Op* op = (Op*)req->data;
        int r = (int)req->result;
        uv_stat_t s = req->statbuf;
        uv_fs_req_cleanup(req);
        if (r < 0) return finish(op, r);
        op->st[0] = S_ISREG(s.st_mode) ? 1 : 0;
        op->st[1] = S_ISDIR(s.st_mode) ? 1 : 0;
        op->st[2] = (double)s.st_size;
        op->st[3] = (double)s.st_mtim.tv_sec * 1000.0 + (double)s.st_mtim.tv_nsec / 1e6;
        finish(op, 0);
      });
      break;
    case K_READ:
      op->syscall = "open";
      rc = uv_fs_open(L, &op->req, op->a.c_str(), O_RDONLY, 0, [](uv_fs_t* req) {
        Op* op = (Op*)req->data;
        int r = (int)req->result;
        uv_fs_req_cleanup(req);
        if (r < 0) return finish(op, r);
        op->fd = r;
        op->syscall = "read";
        read_chunk(op);
      });
      break;
    case K_WRITE:
      op->syscall = "open";
      rc = uv_fs_open(L, &op->req, op->a.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666, [](uv_fs_t* req) {
        Op* op = (Op*)req->data;
        int r = (int)req->result;
        uv_fs_req_cleanup(req);
        if (r < 0) return finish(op, r);
        op->fd = r;
        op->syscall = "write";
        if (op->data.empty()) return write_close(op, 0);
        write_chunk(op);
      });
      break;
    case K_READDIR:
      op->syscall = "scandir";
      rc = uv_fs_scandir(L, &op->req, op->a.c_str(), 0, [](uv_fs_t* req) {
        Op* op = (Op*)req->data;
        int r = (int)req->result;
        if (r < 0) { uv_fs_req_cleanup(req); return finish(op, r); }
        uv_dirent_t ent;
        while (uv_fs_scandir_next(req, &ent) != UV_EOF) op->names.push_back(ent.name);
        uv_fs_req_cleanup(req);
        finish(op, 0);
      });
      break;
    case K_REALPATH:
      op->syscall = "realpath";
      rc = uv_fs_realpath(L, &op->req, op->a.c_str(), [](uv_fs_t* req) {
        Op* op = (Op*)req->data;
        int r = (int)req->result;
        if (r >= 0) op->data = (char*)req->ptr;
        uv_fs_req_cleanup(req);
        finish(op, r < 0 ? r : 0);
      });
      break;
    case K_MKDIR: op->syscall = "mkdir"; rc = uv_fs_mkdir(L, &op->req, op->a.c_str(), 0777, simple_cb); break;
    case K_UNLINK: op->syscall = "unlink"; rc = uv_fs_unlink(L, &op->req, op->a.c_str(), simple_cb); break;
    case K_RMDIR: op->syscall = "rmdir"; rc = uv_fs_rmdir(L, &op->req, op->a.c_str(), simple_cb); break;
    case K_RENAME: op->syscall = "rename"; rc = uv_fs_rename(L, &op->req, op->a.c_str(), op->b.c_str(), simple_cb); break;
  }
  if (rc < 0) finish(op, rc);
}

// ---- synchronous file operations (libuv in synchronous mode: callback NULL) ----
static int sync_read(const std::string& p, std::string& out, const char** sc) {
  uv_fs_t r;
  *sc = "open";
  int fd = uv_fs_open(L, &r, p.c_str(), O_RDONLY, 0, nullptr); uv_fs_req_cleanup(&r);
  if (fd < 0) return fd;
  size_t filled = 0; int err = 0;
  *sc = "read";
  for (;;) {
    out.resize(filled + 65536);
    uv_buf_t b = uv_buf_init(&out[filled], 65536);
    int n = (int)uv_fs_read(L, &r, fd, &b, 1, -1, nullptr); uv_fs_req_cleanup(&r);
    if (n < 0) { err = n; break; }
    if (n == 0) break;
    filled += (size_t)n;
  }
  out.resize(filled);
  uv_fs_close(L, &r, fd, nullptr); uv_fs_req_cleanup(&r);
  return err;
}
static int sync_write(const std::string& p, const std::string& data, const char** sc) {
  uv_fs_t r;
  *sc = "open";
  int fd = uv_fs_open(L, &r, p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666, nullptr); uv_fs_req_cleanup(&r);
  if (fd < 0) return fd;
  size_t off = 0; int err = 0;
  *sc = "write";
  while (off < data.size()) {
    uv_buf_t b = uv_buf_init(const_cast<char*>(data.data() + off), (unsigned)(data.size() - off));
    int n = (int)uv_fs_write(L, &r, fd, &b, 1, -1, nullptr); uv_fs_req_cleanup(&r);
    if (n <= 0) { err = n < 0 ? n : UV_EIO; break; }
    off += (size_t)n;
  }
  uv_fs_close(L, &r, fd, nullptr); uv_fs_req_cleanup(&r);
  return err;
}

// ---- timers ----
struct Timer { uv_timer_t h; int id; };
static std::map<int, Timer*> g_timers;
static int g_nextTimer = 1;
static void timer_free(uv_handle_t* h) { delete (Timer*)h->data; }
static void on_timer(uv_timer_t* h) {
  Timer* t = (Timer*)h->data;
  int id = t->id;
  if (uv_timer_get_repeat(h) == 0) { g_timers.erase(id); uv_close((uv_handle_t*)h, timer_free); }
  Value fn = G->get_global("__timerFired");
  std::vector<Value> args = {Value::number(id)};
  Result res = G->call(fn, Value(), args);
  if (res.status == Result::Error) fatal(res);
}

int main(int argc, char** argv) {
  if (argc < 3) { std::fprintf(stderr, "usage: host prelude.js entry.js\n"); return 2; }
  std::string prelude;
  if (!slurp(argv[1], prelude)) { std::fprintf(stderr, "no prelude\n"); return 2; }
  L = uv_default_loop();
  State S;
  G = &S;
  if (std::getenv("NFCAST_GC_STRESS")) S.gc_stress = true;
  S.out = [](std::string_view s) { write_fd(1, s); };
  S.err = [](std::string_view s) { write_fd(2, s); };

  S.set_global("__readFile", S.native("__readFile", [](State& S, const CallArgs& a, void*) {
    std::string p = S.str_utf8(a[0]), src;
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || !slurp(p, src)) return NRes::ret(Value());
    return NRes::ret(S.str(src));
  }));
  S.set_global("__kind", S.native("__kind", [](State& S, const CallArgs& a, void*) {
    std::string p = S.str_utf8(a[0]);
    std::error_code ec;
    if (fs::is_regular_file(p, ec)) return NRes::ret(S.str("file"));
    if (fs::is_directory(p, ec)) return NRes::ret(S.str("dir"));
    return NRes::ret(Value());
  }));
  S.set_global("__cwd", S.native("__cwd", [](State& S, const CallArgs&, void*) {
    return NRes::ret(S.str(fs::current_path().string()));
  }));
  // ---- stdin natives: __stdinStart() -> the kind of fd 0 ("tty", "pipe" or "file"), and it starts reading
  S.set_global("__stdinStart", S.native("__stdinStart", [](State& S, const CallArgs&, void*) {
    if (g_stdinKind != 0) return NRes::ret(S.str(g_stdinKind == 1 ? "tty" : g_stdinKind == 2 ? "pipe" : "file"));
    uv_handle_type t = uv_guess_handle(0);
    if (t == UV_TTY) {
      uv_tty_init(L, &g_stdinTty, 0, 1);
      g_stdinKind = 1;
      uv_read_start((uv_stream_t*)&g_stdinTty, child_alloc, stdin_stream_read);
      return NRes::ret(S.str("tty"));
    }
    if (t == UV_NAMED_PIPE) {
      uv_pipe_init(L, &g_stdinPipe, 0);
      uv_pipe_open(&g_stdinPipe, 0);
      g_stdinKind = 2;
      uv_read_start((uv_stream_t*)&g_stdinPipe, child_alloc, stdin_stream_read);
      return NRes::ret(S.str("pipe"));
    }
    g_stdinKind = 3;
    g_stdinFsReq.data = nullptr;
    stdin_fs_next();
    return NRes::ret(S.str("file"));
  }));
  // ---- dns: uv_getaddrinfo on libuv's worker threads. __dnsLookup(id, host, family, flags) -> 0 when started;
  // the answer comes back as __dnsDone(id, error name or "", JSON list of [address, family]).
  S.set_global("__dnsLookup", S.native("__dnsLookup", [](State& S, const CallArgs& a, void*) {
    DnsReq* d = new DnsReq();
    d->id = (int)num(S, a[0]);
    std::string host = S.str_utf8(a[1]);
    int family = (int)num(S, a[2]);
    int flags = (int)num(S, a[3]);
    addrinfo hints;
    std::memset(&hints, 0, sizeof hints);
    hints.ai_family = family == 4 ? AF_INET : family == 6 ? AF_INET6 : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = flags;
    d->req.data = d;
    g_dns[d->id] = d;
    int rc = uv_getaddrinfo(L, &d->req, dns_done, host.c_str(), nullptr, &hints);
    if (rc != 0) { g_dns.erase(d->id); delete d; return NRes::ret(S.str(uv_err_name(rc))); }
    return NRes::ret(Value::boolean(true));
  }));
  // ---- vm: a context is a realm (State::create_realm) with its own built-ins; the prelude copies sandbox values in and out
  S.set_global("__vmNewRealm", S.native("__vmNewRealm", [](State& S, const CallArgs&, void*) {
    return NRes::ret(Value::number(S.create_realm()));
  }));
  S.set_global("__vmGlobal", S.native("__vmGlobal", [](State& S, const CallArgs& a, void*) {
    int was = S.enter_realm((int)num(S, a[0]));
    Value g = S.global();
    S.enter_realm(was);
    return NRes::ret(g);
  }));
  S.set_global("__vmRun", S.native("__vmRun", [](State& S, const CallArgs& a, void*) {
    int realm = (int)num(S, a[0]);
    std::string code = S.str_utf8(a[1]), file = a[2].is_undefined() ? std::string("evalmachine.<anonymous>") : S.str_utf8(a[2]);
    int was = S.enter_realm(realm);
    Result r = S.exec(code, file);
    S.enter_realm(was);
    if (r.status == Result::Error) {
      if (r.parse_error || !r.value.is_object()) return S.error(r.exc_type.empty() ? "Error" : r.exc_type, r.message);
      return S.raise(r.value);
    }
    return NRes::ret(r.value);
  }));
  S.set_global("__bridgeLoad", S.native("__bridgeLoad", [](State& S, const CallArgs& a, void*) {
    std::string p = S.str_utf8(a[0]);
    Result r = S.exec_module("__bridge:" + p, "");
    if (r.status == Result::Error) return S.error("Error", r.message);
    return NRes::ret();
  }));
  S.module_loader = [&S](const std::string& spec, const std::string& referrer, std::string& name, std::string& source) -> bool {
    Value fn = S.get_global("__resolveESM");
    std::vector<Value> args = {S.str(spec), S.str(referrer)};
    Result r = S.call(fn, Value(), args);
    if (r.status != Result::Done || !r.value.is_object()) return false;
    Value e, n, s;
    if (S.get(r.value, "error", &e) && !e.is_undefined()) { std::fprintf(stderr, "%s\n", S.str_utf8(e).c_str()); return false; }
    if (!S.get(r.value, "name", &n) || !S.get(r.value, "source", &s)) return false;
    name = S.str_utf8(n); source = S.str_utf8(s);
    return true;
  };

  // ---- I/O natives ----
  // __fsSync(kind, path, arg, asText) -> {err, result}
  S.set_global("__fsSync", S.native("__fsSync", [](State& S, const CallArgs& a, void*) {
    std::string kind = S.str_utf8(a[0]), p = S.str_utf8(a[1]), sc;
    bool asText = S.truthy(a[3]);
    int rc = 0; const char* syscall = kind.c_str();
    Value res;
    if (kind == "readFile") {
      std::string out; const char* s2 = "open"; rc = sync_read(p, out, &s2); syscall = s2;
      if (rc == 0) res = asText ? S.str(out) : S.array_buffer(out.data(), out.size());
    } else if (kind == "writeFile") {
      std::string data; if (!bytes_of(S, a[2], data)) return S.error("TypeError", "data must be a string or a buffer");
      const char* s2 = "open"; rc = sync_write(p, data, &s2); syscall = s2;
    } else if (kind == "stat") {
      uv_fs_t r; rc = uv_fs_stat(L, &r, p.c_str(), nullptr);
      if (rc == 0) {
        uv_stat_t s = r.statbuf;
        std::vector<Value> v = {Value::boolean(S_ISREG(s.st_mode)), Value::boolean(S_ISDIR(s.st_mode)),
          Value::number((double)s.st_size), Value::number((double)s.st_mtim.tv_sec * 1000.0 + (double)s.st_mtim.tv_nsec / 1e6)};
        res = S.array(v);
      }
      uv_fs_req_cleanup(&r);
    } else if (kind == "readdir") {
      uv_fs_t r; rc = (int)uv_fs_scandir(L, &r, p.c_str(), 0, nullptr);
      if (rc >= 0) {
        std::vector<Value> v; uv_dirent_t ent;
        while (uv_fs_scandir_next(&r, &ent) != UV_EOF) v.push_back(S.str(ent.name));
        res = S.array(v);
      }
      uv_fs_req_cleanup(&r);
    } else if (kind == "realpath") {
      uv_fs_t r; rc = uv_fs_realpath(L, &r, p.c_str(), nullptr);
      if (rc == 0) res = S.str((char*)r.ptr);
      uv_fs_req_cleanup(&r);
    } else {
      uv_fs_t r; std::string b = S.str_utf8(a[2]);
      if (kind == "mkdir") rc = uv_fs_mkdir(L, &r, p.c_str(), 0777, nullptr);
      else if (kind == "unlink") rc = uv_fs_unlink(L, &r, p.c_str(), nullptr);
      else if (kind == "rmdir") rc = uv_fs_rmdir(L, &r, p.c_str(), nullptr);
      else if (kind == "rename") rc = uv_fs_rename(L, &r, p.c_str(), b.c_str(), nullptr);
      uv_fs_req_cleanup(&r);
    }
    Value o = S.object();
    S.define(o, "err", rc < 0 ? err_obj(S, rc, syscall, p) : Value());
    S.define(o, "result", res);
    return NRes::ret(o);
  }));
  // __fsAsync(kind, path, arg, asText, id): completes through globalThis.__ioDone(id, err, result)
  S.set_global("__fsAsync", S.native("__fsAsync", [](State& S, const CallArgs& a, void*) {
    Op* op = new Op();
    std::string kind = S.str_utf8(a[0]);
    op->a = S.str_utf8(a[1]);
    op->asText = S.truthy(a[3]);
    op->id = (int)num(S, a[4]);
    if (kind == "stat") op->kind = K_STAT;
    else if (kind == "readFile") op->kind = K_READ;
    else if (kind == "writeFile") { op->kind = K_WRITE; if (!bytes_of(S, a[2], op->data)) { delete op; return S.error("TypeError", "data must be a string or a buffer"); } }
    else if (kind == "readdir") op->kind = K_READDIR;
    else if (kind == "mkdir") op->kind = K_MKDIR;
    else if (kind == "unlink") op->kind = K_UNLINK;
    else if (kind == "rmdir") op->kind = K_RMDIR;
    else if (kind == "realpath") op->kind = K_REALPATH;
    else if (kind == "rename") { op->kind = K_RENAME; op->b = S.str_utf8(a[2]); }
    else { delete op; return S.error("TypeError", "unknown fs operation " + kind); }
    start(op);
    return NRes::ret();
  }));
  // timers
  S.set_global("__timerStart", S.native("__timerStart", [](State& S, const CallArgs& a, void*) {
    Timer* t = new Timer();
    t->id = g_nextTimer++;
    uv_timer_init(L, &t->h);
    t->h.data = t;
    uint64_t ms = (uint64_t)num(S, a[0]);
    bool repeat = S.truthy(a[1]);
    uv_timer_start(&t->h, on_timer, ms, repeat ? ms : 0);
    g_timers[t->id] = t;
    return NRes::ret(Value::number(t->id));
  }));
  S.set_global("__timerStop", S.native("__timerStop", [](State& S, const CallArgs& a, void*) {
    int id = (int)num(S, a[0]);
    auto it = g_timers.find(id);
    if (it != g_timers.end()) {
      Timer* t = it->second;
      g_timers.erase(it);
      uv_timer_stop(&t->h);
      uv_close((uv_handle_t*)&t->h, timer_free);
    }
    return NRes::ret();
  }));
  S.set_global("__writeFd", S.native("__writeFd", [](State& S, const CallArgs& a, void*) {
    std::string data;
    if (!bytes_of(S, a[1], data)) return S.error("TypeError", "chunk must be a string or a buffer");
    write_fd((int)num(S, a[0]), data);
    return NRes::ret();
  }));
  S.set_global("__sysinfo", S.native("__sysinfo", [](State& S, const CallArgs&, void*) {
    struct utsname u; uname(&u);
    const char* home = std::getenv("HOME");
    struct passwd* pw = getpwuid(getuid());
    Value o = S.object();
    S.define(o, "hostname", S.str(u.nodename));
    S.define(o, "sysname", S.str(u.sysname));
    S.define(o, "release", S.str(u.release));
    S.define(o, "machine", S.str(u.machine));
    S.define(o, "cpus", Value::number((double)sysconf(_SC_NPROCESSORS_ONLN)));
    S.define(o, "home", S.str(home ? home : (pw ? pw->pw_dir : "/")));
    S.define(o, "username", S.str(pw ? pw->pw_name : ""));
    S.define(o, "uid", Value::number((double)getuid()));
    S.define(o, "gid", Value::number((double)getgid()));
    S.define(o, "tmp", S.str(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp"));
    return NRes::ret(o);
  }));
  S.set_global("__isatty", S.native("__isatty", [](State& S, const CallArgs& a, void*) {
    return NRes::ret(Value::boolean(isatty((int)num(S, a[0])) == 1));
  }));
  // __digest(algo, bytes) -> ArrayBuffer, or undefined when OpenSSL has no such digest
  S.set_global("__digest", S.native("__digest", [](State& S, const CallArgs& a, void*) {
    const EVP_MD* md = EVP_get_digestbyname(S.str_utf8(a[0]).c_str());
    if (!md) return NRes::ret(Value());
    std::size_t n = 0;
    std::uint8_t* p = S.buffer_bytes(a[1], &n);
    static const unsigned char empty[1] = {0};
    unsigned char out[EVP_MAX_MD_SIZE]; unsigned int len = 0;
    if (EVP_Digest(p ? p : empty, n, out, &len, md, nullptr) != 1) return NRes::ret(Value());
    return NRes::ret(S.array_buffer(out, len));
  }));
  // __hmac(algo, key, bytes) -> ArrayBuffer, or undefined
  S.set_global("__hmac", S.native("__hmac", [](State& S, const CallArgs& a, void*) {
    const EVP_MD* md = EVP_get_digestbyname(S.str_utf8(a[0]).c_str());
    if (!md) return NRes::ret(Value());
    std::size_t kn = 0, n = 0;
    std::uint8_t* k = S.buffer_bytes(a[1], &kn);
    std::uint8_t* p = S.buffer_bytes(a[2], &n);
    static const unsigned char empty[1] = {0};
    unsigned char out[EVP_MAX_MD_SIZE]; unsigned int len = 0;
    if (!HMAC(md, k ? k : empty, (int)kn, p ? p : empty, n, out, &len)) return NRes::ret(Value());
    return NRes::ret(S.array_buffer(out, len));
  }));
  // ---- child processes (see the helpers above) ----
  // __spawn(file, argsNul, cwd, envNul, stdio) -> id, or the libuv error name. stdio: one letter per fd, p pipe, i inherit, n ignore
  S.set_global("__spawn", S.native("__spawn", [](State& S, const CallArgs& a, void*) {
    std::string file = S.str_utf8(a[0]), cwd = S.str_utf8(a[2]), spec = S.str_utf8(a[4]);
    std::vector<std::string> argv = split_nul(S.str_utf8(a[1])), envv = split_nul(S.str_utf8(a[3]));
    std::vector<char*> cargs, cenv;
    for (auto& s : argv) cargs.push_back(&s[0]);
    cargs.push_back(nullptr);
    for (auto& s : envv) cenv.push_back(&s[0]);
    cenv.push_back(nullptr);
    uv_stdio_container_t stdio[3];
    Proc* p = new Proc();
    p->id = g_nextProc++;
    for (int i = 0; i < 3; i++) {
      char c = i < (int)spec.size() ? spec[i] : 'n';
      if (c == 'p') {
        ChildPipe* cp = &p->pipes[i];
        cp->p = p; cp->fd = i; cp->open = true;
        uv_pipe_init(L, &cp->h, 0);
        cp->h.data = cp;
        stdio[i].flags = (uv_stdio_flags)(UV_CREATE_PIPE | (i == 0 ? UV_READABLE_PIPE : UV_WRITABLE_PIPE));
        stdio[i].data.stream = (uv_stream_t*)&cp->h;
        p->handles++;
      } else if (c == 'i') {
        stdio[i].flags = UV_INHERIT_FD; stdio[i].data.fd = i;
      } else {
        stdio[i].flags = UV_IGNORE;
      }
    }
    uv_process_options_t opts;
    std::memset(&opts, 0, sizeof opts);
    opts.exit_cb = child_exit;
    opts.file = file.c_str();
    opts.args = cargs.data();
    opts.env = cenv.data();
    opts.cwd = cwd.empty() ? nullptr : cwd.c_str();
    opts.stdio_count = 3;
    opts.stdio = stdio;
    int rc = uv_spawn(L, &p->proc, &opts);
    if (rc < 0) {
      p->proc.data = p;
      p->handles++;
      uv_close((uv_handle_t*)&p->proc, child_proc_closed);
      for (int i = 0; i < 3; i++) if (spec.size() > (size_t)i && spec[i] == 'p') uv_close((uv_handle_t*)&p->pipes[i].h, child_pipe_closed);
      return NRes::ret(S.str(uv_err_name(rc)));
    }
    p->proc.data = p;
    p->handles++;
    g_procs[p->id] = p;
    for (int i = 1; i < 3; i++) if (spec.size() > (size_t)i && spec[i] == 'p') uv_read_start((uv_stream_t*)&p->pipes[i].h, child_alloc, child_read);
    return NRes::ret(Value::number(p->id));
  }));
  S.set_global("__childPid", S.native("__childPid", [](State& S, const CallArgs& a, void*) {
    auto it = g_procs.find((int)num(S, a[0]));
    return NRes::ret(Value::number(it == g_procs.end() ? 0 : it->second->proc.pid));
  }));
  S.set_global("__childWrite", S.native("__childWrite", [](State& S, const CallArgs& a, void*) {
    auto it = g_procs.find((int)num(S, a[0]));
    std::string data;
    if (it == g_procs.end() || !it->second->pipes[0].open || !bytes_of(S, a[1], data)) return NRes::ret(Value::boolean(false));
    WReq* r = new WReq();
    r->data = data;
    r->buf = uv_buf_init(&r->data[0], r->data.size());
    uv_write(&r->w, (uv_stream_t*)&it->second->pipes[0].h, &r->buf, 1, child_write_done);
    return NRes::ret(Value::boolean(true));
  }));
  S.set_global("__childEnd", S.native("__childEnd", [](State& S, const CallArgs& a, void*) {
    auto it = g_procs.find((int)num(S, a[0]));
    if (it == g_procs.end() || !it->second->pipes[0].open) return NRes::ret(Value::boolean(false));
    ChildPipe* cp = &it->second->pipes[0];
    cp->open = false;
    SReq* r = new SReq();
    uv_shutdown(&r->s, (uv_stream_t*)&cp->h, child_shutdown_done);
    return NRes::ret(Value::boolean(true));
  }));
  S.set_global("__childKill", S.native("__childKill", [](State& S, const CallArgs& a, void*) {
    auto it = g_procs.find((int)num(S, a[0]));
    if (it == g_procs.end()) return NRes::ret(Value::boolean(false));
    return NRes::ret(Value::boolean(uv_process_kill(&it->second->proc, (int)num(S, a[1])) == 0));
  }));
  // __spawnSync(file, argsNul, cwd, envNul, stdio, input) -> {error, exited, status, signal, stdout, stderr}
  S.set_global("__spawnSync", S.native("__spawnSync", [](State& S, const CallArgs& a, void*) {
    std::string file = S.str_utf8(a[0]), cwd = S.str_utf8(a[2]), spec = S.str_utf8(a[4]), input;
    if (!bytes_of(S, a[5], input)) input.clear();
    std::vector<std::string> argv = split_nul(S.str_utf8(a[1])), envv = split_nul(S.str_utf8(a[3]));
    std::vector<char*> cargs, cenv;
    for (auto& s : argv) cargs.push_back(&s[0]);
    cargs.push_back(nullptr);
    for (auto& s : envv) cenv.push_back(&s[0]);
    cenv.push_back(nullptr);
    SyncCtx* c = new SyncCtx();
    uv_loop_init(&c->loop);
    uv_stdio_container_t stdio[3];
    for (int i = 0; i < 3; i++) {
      char k = i < (int)spec.size() ? spec[i] : 'n';
      if (k == 'p') {
        uv_pipe_init(&c->loop, &c->pipes[i], 0);
        c->pipes[i].data = c; c->open[i] = true; c->handles++;
        stdio[i].flags = (uv_stdio_flags)(UV_CREATE_PIPE | (i == 0 ? UV_READABLE_PIPE : UV_WRITABLE_PIPE));
        stdio[i].data.stream = (uv_stream_t*)&c->pipes[i];
      } else if (k == 'i') {
        stdio[i].flags = UV_INHERIT_FD; stdio[i].data.fd = i;
      } else {
        stdio[i].flags = UV_IGNORE;
      }
    }
    uv_process_options_t opts;
    std::memset(&opts, 0, sizeof opts);
    opts.exit_cb = sync_exit;
    opts.file = file.c_str();
    opts.args = cargs.data();
    opts.env = cenv.data();
    opts.cwd = cwd.empty() ? nullptr : cwd.c_str();
    opts.stdio_count = 3;
    opts.stdio = stdio;
    std::string err;
    int rc = uv_spawn(&c->loop, &c->proc, &opts);
    if (rc < 0) {
      err = uv_err_name(rc);
      c->proc.data = c; c->handles++;
      uv_close((uv_handle_t*)&c->proc, sync_closed);
      for (int i = 0; i < 3; i++) if (c->open[i]) uv_close((uv_handle_t*)&c->pipes[i], sync_closed);
    } else {
      c->proc.data = c; c->handles++;
      if (c->open[0]) {
        if (!input.empty()) {
          WReq* w = new WReq();
          w->data = input;
          w->buf = uv_buf_init(&w->data[0], w->data.size());
          uv_write(&w->w, (uv_stream_t*)&c->pipes[0], &w->buf, 1, child_write_done);
        }
        SReq* sh = new SReq();
        uv_shutdown(&sh->s, (uv_stream_t*)&c->pipes[0], sync_shutdown_done);
        c->open[0] = false;
      }
      for (int i = 1; i < 3; i++) if (c->open[i]) uv_read_start((uv_stream_t*)&c->pipes[i], child_alloc, sync_read);
      uv_run(&c->loop, UV_RUN_DEFAULT);
    }
    uv_run(&c->loop, UV_RUN_DEFAULT);
    uv_loop_close(&c->loop);
    Value o = S.object();
    S.define(o, "error", err.empty() ? Value() : S.str(err));
    S.define(o, "exited", Value::boolean(c->exited));
    S.define(o, "status", Value::number((double)c->status));
    S.define(o, "signal", Value::number(c->sig));
    static const char none[1] = {0};
    for (int i = 1; i < 3; i++) {
      const std::string& b = c->out[i];
      S.define(o, i == 1 ? "stdout" : "stderr", S.array_buffer(b.empty() ? none : b.data(), b.size()));
    }
    delete c;
    return NRes::ret(o);
  }));
  // ---- TCP natives (see the helpers above) ----
  S.set_global("__netListen", S.native("__netListen", [](State& S, const CallArgs& a, void*) {
    sockaddr_in addr;
    if (!net_addr(S.str_utf8(a[0]), (int)num(S, a[1]), &addr)) return NRes::ret(S.str("EINVAL"));
    NetSock* s = net_new();
    int rc = uv_tcp_bind(&s->h, (const sockaddr*)&addr, 0);
    if (rc == 0) rc = uv_listen((uv_stream_t*)&s->h, 511, net_accept_cb);
    if (rc != 0) { net_close_sock(s); return NRes::ret(S.str(uv_err_name(rc))); }
    return NRes::ret(Value::number(s->id));
  }));
  S.set_global("__netAddress", S.native("__netAddress", [](State& S, const CallArgs& a, void*) {
    auto it = g_socks.find((int)num(S, a[0]));
    if (it == g_socks.end()) return NRes::ret(S.str("null"));
    sockaddr_storage ss; int len = sizeof ss;
    if (uv_tcp_getsockname(&it->second->h, (sockaddr*)&ss, &len) != 0) return NRes::ret(S.str("null"));
    char ip[64] = {0};
    int port = 0;
    if (ss.ss_family == AF_INET) { sockaddr_in* i4 = (sockaddr_in*)&ss; uv_ip4_name(i4, ip, sizeof ip); port = ntohs(i4->sin_port); }
    else { sockaddr_in6* i6 = (sockaddr_in6*)&ss; uv_ip6_name(i6, ip, sizeof ip); port = ntohs(i6->sin6_port); }
    std::string fam = ss.ss_family == AF_INET ? "IPv4" : "IPv6";
    return NRes::ret(S.str("{\"address\":" + json_str(ip) + ",\"family\":\"" + fam + "\",\"port\":" + std::to_string(port) + "}"));
  }));
  S.set_global("__netConnect", S.native("__netConnect", [](State& S, const CallArgs& a, void*) {
    sockaddr_in addr;
    if (!net_addr(S.str_utf8(a[0]), (int)num(S, a[1]), &addr)) return NRes::ret(S.str("ENOTFOUND"));
    NetSock* s = net_new();
    uv_connect_t* req = new uv_connect_t();
    int rc = uv_tcp_connect(req, &s->h, (const sockaddr*)&addr, net_connect_cb);
    if (rc != 0) { delete req; net_close_sock(s); return NRes::ret(S.str(uv_err_name(rc))); }
    return NRes::ret(Value::number(s->id));
  }));
  S.set_global("__netWrite", S.native("__netWrite", [](State& S, const CallArgs& a, void*) {
    auto it = g_socks.find((int)num(S, a[0]));
    std::string data;
    if (it == g_socks.end() || !it->second->open || !bytes_of(S, a[1], data)) return NRes::ret(Value::boolean(false));
    WReq* r = new WReq();
    r->data = data;
    r->buf = uv_buf_init(&r->data[0], r->data.size());
    uv_write(&r->w, (uv_stream_t*)&it->second->h, &r->buf, 1, child_write_done);
    return NRes::ret(Value::boolean(true));
  }));
  S.set_global("__netEnd", S.native("__netEnd", [](State& S, const CallArgs& a, void*) {
    auto it = g_socks.find((int)num(S, a[0]));
    if (it == g_socks.end() || !it->second->open) return NRes::ret(Value::boolean(false));
    SReq* r = new SReq();
    uv_shutdown(&r->s, (uv_stream_t*)&it->second->h, [](uv_shutdown_t* s, int) { delete (SReq*)s; });
    return NRes::ret(Value::boolean(true));
  }));
  S.set_global("__netClose", S.native("__netClose", [](State& S, const CallArgs& a, void*) {
    auto it = g_socks.find((int)num(S, a[0]));
    if (it != g_socks.end()) net_close_sock(it->second);
    return NRes::ret(Value());
  }));
  // ---- TLS natives (see tls_helpers above). __tlsCreate(sock, server, name, verify, ca, cert, key) -> id or an error text
  S.set_global("__tlsCreate", S.native("__tlsCreate", [](State& S, const CallArgs& a, void*) {
    bool server = S.truthy(a[1]);
    std::string name = a[2].is_undefined() ? "" : S.str_utf8(a[2]);
    bool verify = S.truthy(a[3]);
    std::string ca = a[4].is_undefined() ? "" : S.str_utf8(a[4]);
    std::string cert = a[5].is_undefined() ? "" : S.str_utf8(a[5]);
    std::string key = a[6].is_undefined() ? "" : S.str_utf8(a[6]);
    SSL_CTX* ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
    if (!ctx) return NRes::ret(S.str(tls_error_text()));
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    auto fail = [&](const std::string& why) { SSL_CTX_free(ctx); return NRes::ret(S.str(why)); };
    if (!cert.empty()) {
      std::vector<X509*> chain;
      if (!tls_load_certs(cert, chain)) return fail("no certificate");
      int used = SSL_CTX_use_certificate(ctx, chain[0]);
      X509_free(chain[0]);
      if (used != 1) { for (size_t i = 1; i < chain.size(); i++) X509_free(chain[i]); return fail(tls_error_text()); }
      for (size_t i = 1; i < chain.size(); i++) SSL_CTX_add_extra_chain_cert(ctx, chain[i]);  // the context keeps these
      if (!key.empty()) {
        BIO* kb = BIO_new_mem_buf(key.data(), (int)key.size());
        EVP_PKEY* pk = PEM_read_bio_PrivateKey(kb, nullptr, nullptr, nullptr);
        BIO_free(kb);
        if (!pk) return fail("bad private key");
        int ok = SSL_CTX_use_PrivateKey(ctx, pk);
        EVP_PKEY_free(pk);
        if (ok != 1) return fail(tls_error_text());
      }
    }
    if (server && cert.empty()) return fail("no certificate");
    if (!server && verify) {
      SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
      if (!ca.empty()) {
        std::vector<X509*> roots;
        tls_load_certs(ca, roots);
        X509_STORE* st = SSL_CTX_get_cert_store(ctx);
        for (X509* x : roots) { X509_STORE_add_cert(st, x); X509_free(x); }
      } else {
        SSL_CTX_set_default_verify_paths(ctx);
      }
    }
    SSL* ssl = SSL_new(ctx);
    if (!ssl) return fail(tls_error_text());
    if (!server) {
      if (!name.empty() && !looks_like_ip(name)) SSL_set_tlsext_host_name(ssl, name.c_str());
      if (verify && !name.empty()) {
        X509_VERIFY_PARAM* vp = SSL_get0_param(ssl);
        if (looks_like_ip(name)) X509_VERIFY_PARAM_set1_ip_asc(vp, name.c_str());
        else X509_VERIFY_PARAM_set1_host(vp, name.c_str(), name.size());
      }
      SSL_set_connect_state(ssl);
    } else {
      SSL_set_accept_state(ssl);
    }
    BIO* rb = BIO_new(BIO_s_mem());
    BIO* wb = BIO_new(BIO_s_mem());
    SSL_set_bio(ssl, rb, wb);
    TlsConn* t = new TlsConn();
    t->id = g_nextTls++;
    t->sock = (int)num(S, a[0]);
    t->ssl = ssl;
    t->ctx = ctx;
    t->server = server;
    g_tls[t->id] = t;
    return NRes::ret(Value::number(t->id));
  }));
  S.set_global("__tlsFeed", S.native("__tlsFeed", [](State& S, const CallArgs& a, void*) {
    TlsConn* t = tls_find((int)num(S, a[0]));
    if (!t) return NRes::ret(Value());
    std::string in;
    if (!a[1].is_undefined() && bytes_of(S, a[1], in) && !in.empty()) BIO_write(SSL_get_rbio(t->ssl), in.data(), (int)in.size());
    tls_pump(t);
    return NRes::ret(Value());
  }));
  S.set_global("__tlsWrite", S.native("__tlsWrite", [](State& S, const CallArgs& a, void*) {
    TlsConn* t = tls_find((int)num(S, a[0]));
    std::string data;
    if (!t || !t->secure || !bytes_of(S, a[1], data)) return NRes::ret(Value::boolean(false));
    size_t off = 0;
    while (off < data.size()) {
      int n = SSL_write(t->ssl, data.data() + off, (int)std::min<size_t>(data.size() - off, 16384));
      if (n <= 0) { ERR_clear_error(); return NRes::ret(Value::boolean(false)); }
      off += (size_t)n;
    }
    tls_flush(t);
    return NRes::ret(Value::boolean(true));
  }));
  S.set_global("__tlsEnd", S.native("__tlsEnd", [](State& S, const CallArgs& a, void*) {
    TlsConn* t = tls_find((int)num(S, a[0]));
    if (t && t->secure) { SSL_shutdown(t->ssl); ERR_clear_error(); tls_flush(t); }
    return NRes::ret(Value());
  }));
  S.set_global("__tlsFree", S.native("__tlsFree", [](State& S, const CallArgs& a, void*) {
    auto it = g_tls.find((int)num(S, a[0]));
    if (it == g_tls.end()) return NRes::ret(Value());
    TlsConn* t = it->second;
    if (t->dead) return NRes::ret(Value());
    t->dead = true;
    if (!t->busy) { g_tls.erase(it); SSL_free(t->ssl); SSL_CTX_free(t->ctx); delete t; }
    return NRes::ret(Value());
  }));
  S.set_global("__tlsInfo", S.native("__tlsInfo", [](State& S, const CallArgs& a, void*) {
    TlsConn* t = tls_find((int)num(S, a[0]));
    if (!t) return NRes::ret(S.str("{}"));
    long v = SSL_get_verify_result(t->ssl);
    X509* peer = SSL_get1_peer_certificate(t->ssl);
    std::string subj, iss;
    char buf[512];
    if (peer) {
      X509_NAME_oneline(X509_get_subject_name(peer), buf, sizeof buf); subj = buf;
      X509_NAME_oneline(X509_get_issuer_name(peer), buf, sizeof buf); iss = buf;
      X509_free(peer);
    }
    bool authorized = !t->server && v == X509_V_OK && !subj.empty();
    std::string j = "{\"authorized\":" + std::string(authorized ? "true" : "false")
      + ",\"authorizationError\":" + (v == X509_V_OK ? std::string("null") : json_str(tls_code_for(v)))
      + ",\"protocol\":" + json_str(SSL_get_version(t->ssl))
      + ",\"cipher\":" + json_str(SSL_get_cipher_name(t->ssl))
      + ",\"subject\":" + json_str(subj) + ",\"issuer\":" + json_str(iss) + "}";
    return NRes::ret(S.str(j));
  }));
  // ---- HTTP/1 parser, streaming (http_parser): __httpNew(isResponse) -> id; __httpFeed(id, bytes); __httpFree(id)
  S.set_global("__httpNew", S.native("__httpNew", [](State& S, const CallArgs& a, void*) {
    HttpStream* h = new HttpStream();
    h->id = g_nextHttp++;
    h->response = S.truthy(a[0]);
    http_parser_init(&h->p, h->response ? HTTP_RESPONSE : HTTP_REQUEST);
    h->p.data = h;
    g_http[h->id] = h;
    return NRes::ret(Value::number(h->id));
  }));
  S.set_global("__httpFree", S.native("__httpFree", [](State& S, const CallArgs& a, void*) {
    auto it = g_http.find((int)num(S, a[0]));
    if (it != g_http.end()) { delete it->second; g_http.erase(it); }
    return NRes::ret(Value());
  }));
  S.set_global("__httpFeed", S.native("__httpFeed", [](State& S, const CallArgs& a, void*) {
    auto it = g_http.find((int)num(S, a[0]));
    if (it == g_http.end()) return NRes::ret(Value::boolean(false));
    HttpStream* h = it->second;
    std::string in;
    if (!bytes_of(S, a[1], in)) in.clear();
    static http_parser_settings st;
    static bool init = false;
    if (!init) {
      std::memset(&st, 0, sizeof st);
      st.on_message_begin = [](http_parser* p) { HttpStream* h = (HttpStream*)p->data; h->url.clear(); h->status.clear(); h->headers.clear(); h->in_value = false; h->method = http_method_str((enum http_method)p->method); return 0; };
      st.on_url = [](http_parser* p, const char* at, size_t n) { ((HttpStream*)p->data)->url.append(at, n); return 0; };
      st.on_status = [](http_parser* p, const char* at, size_t n) { ((HttpStream*)p->data)->status.append(at, n); return 0; };
      st.on_header_field = [](http_parser* p, const char* at, size_t n) {
        HttpStream* h = (HttpStream*)p->data;
        if (h->in_value || h->headers.empty()) { h->headers.push_back({}); h->in_value = false; }
        h->headers.back().first.append(at, n); return 0;
      };
      st.on_header_value = [](http_parser* p, const char* at, size_t n) {
        HttpStream* h = (HttpStream*)p->data;
        h->in_value = true;
        h->headers.back().second.append(at, n); return 0;
      };
      st.on_headers_complete = [](http_parser* p) {
        HttpStream* h = (HttpStream*)p->data;
        std::string j = "{\"method\":" + json_str(h->response ? "" : h->method)
          + ",\"url\":" + json_str(h->url) + ",\"status\":" + std::to_string(p->status_code)
          + ",\"statusText\":" + json_str(h->status)
          + ",\"httpVersion\":" + json_str(std::to_string(p->http_major) + "." + std::to_string(p->http_minor))
          + ",\"keepAlive\":" + (http_should_keep_alive(p) ? "true" : "false") + ",\"headers\":[";
        for (size_t i = 0; i < h->headers.size(); i++) {
          if (i) j += ",";
          j += "[" + json_str(h->headers[i].first) + "," + json_str(h->headers[i].second) + "]";
        }
        http_emit(h->id, "headers", G->str(j + "]}"), Value());
        return 0;
      };
      st.on_body = [](http_parser* p, const char* at, size_t n) { HttpStream* h = (HttpStream*)p->data; http_emit(h->id, "body", G->array_buffer(at, n), Value()); return 0; };
      st.on_message_complete = [](http_parser* p) { HttpStream* h = (HttpStream*)p->data; http_emit(h->id, "complete", Value(), Value()); return 0; };
      init = true;
    }
    size_t used = http_parser_execute(&h->p, &st, in.data(), in.size());
    enum http_errno e = HTTP_PARSER_ERRNO(&h->p);
    if (e != HPE_OK) {
      http_emit(h->id, "error", G->str(http_errno_description(e)), Value());
      return NRes::ret(Value::boolean(false));
    }
    (void)used;
    return NRes::ret(Value::boolean(true));
  }));
  // __env() -> JSON object of the process environment
  S.set_global("__env", S.native("__env", [](State& S, const CallArgs&, void*) {
    extern char** environ;
    std::string j = "{";
    bool first = true;
    for (char** e = environ; e && *e; e++) {
      std::string kv = *e;
      size_t eq = kv.find('=');
      if (eq == std::string::npos) continue;
      j += (first ? "" : ",") + json_str(kv.substr(0, eq)) + ":" + json_str(kv.substr(eq + 1));
      first = false;
    }
    return NRes::ret(S.str(j + "}"));
  }));
  // __random(n) -> ArrayBuffer of n bytes from getrandom(2)
  S.set_global("__random", S.native("__random", [](State& S, const CallArgs& a, void*) {
    std::size_t n = (std::size_t)num(S, a[0]);
    std::vector<unsigned char> buf(n);
    std::size_t off = 0;
    while (off < n) {
      ssize_t r = getrandom(buf.data() + off, n - off, 0);
      if (r <= 0) return S.error("Error", "getrandom failed");
      off += (std::size_t)r;
    }
    return NRes::ret(S.array_buffer(buf.data(), n));
  }));
  // ---- zlib natives (dlopen; see helpers above) ----
  S.set_global("__zlibAvailable", S.native("__zlibAvailable", [](State& S, const CallArgs&, void*) {
    return NRes::ret(Value::boolean(zlib_load()));
  }));
  // __zlib(mode, bytes, level): mode is deflate, gzip, raw, inflate, gunzip or inflateRaw
  S.set_global("__zlib", S.native("__zlib", [](State& S, const CallArgs& a, void*) {
    if (!zlib_load()) return S.error("Error", "zlib is not available on this system");
    std::string mode = S.str_utf8(a[0]);
    std::string in;
    if (!bytes_of(S, a[1], in)) return S.error("TypeError", "data must be a string or a buffer");
    int level = (int)num(S, a[2]);
    bool inflating = mode == "inflate" || mode == "gunzip" || mode == "inflateRaw";
    int wbits = (mode == "deflate" || mode == "inflate") ? 15 : (mode == "gzip" || mode == "gunzip") ? 31 : -15;
    ZS z; std::memset(&z, 0, sizeof z);
    std::string out;
    std::vector<unsigned char> buf(1 << 16);
    int rc;
    if (!inflating) {
      if (z_deflateInit2(&z, level, 8, wbits, 8, 0, z_version(), (int)sizeof z) != 0) return S.error("Error", "deflateInit2 failed");
      z.next_in = (const unsigned char*)in.data(); z.avail_in = (unsigned)in.size();
      do {
        z.next_out = buf.data(); z.avail_out = (unsigned)buf.size();
        rc = z_deflate(&z, 4 /* Z_FINISH */);
        out.append((char*)buf.data(), buf.size() - z.avail_out);
      } while (rc == 0);
      z_deflateEnd(&z);
      if (rc != 1) return S.error("Error", "deflate failed");
    } else {
      if (z_inflateInit2(&z, wbits, z_version(), (int)sizeof z) != 0) return S.error("Error", "inflateInit2 failed");
      z.next_in = (const unsigned char*)in.data(); z.avail_in = (unsigned)in.size();
      for (;;) {
        z.next_out = buf.data(); z.avail_out = (unsigned)buf.size();
        rc = z_inflate(&z, 0 /* Z_NO_FLUSH */);
        out.append((char*)buf.data(), buf.size() - z.avail_out);
        if (rc == 1 /* Z_STREAM_END */) break;
        if (rc == -5 /* Z_BUF_ERROR */ && z.avail_in == 0) { z_inflateEnd(&z); return S.error("Error", "unexpected end of file"); }
        if (rc != 0 && rc != -5) {
          std::string msg = z.msg ? z.msg : "invalid input";
          z_inflateEnd(&z);
          return S.error("Error", "zlib: " + msg);
        }
      }
      z_inflateEnd(&z);
    }
    return NRes::ret(S.array_buffer(out.data(), out.size()));
  }));
  // __httpParseRequest(bytes) -> JSON text of the request line and headers as http_parser reads them
  S.set_global("__httpParseRequest", S.native("__httpParseRequest", [](State& S, const CallArgs& a, void*) {
    std::string in;
    if (!bytes_of(S, a[0], in)) return S.error("TypeError", "data must be a string or a buffer");
    HttpReq r;
    http_parser p; http_parser_init(&p, HTTP_REQUEST);
    http_parser_settings st; std::memset(&st, 0, sizeof st);
    st.on_url = [](http_parser* p, const char* at, size_t n) { ((HttpReq*)p->data)->url.append(at, n); return 0; };
    st.on_header_field = [](http_parser* p, const char* at, size_t n) {
      HttpReq* r = (HttpReq*)p->data;
      if (r->in_value || r->headers.empty()) { r->headers.push_back({}); r->in_value = false; }
      r->headers.back().first.append(at, n); return 0;
    };
    st.on_header_value = [](http_parser* p, const char* at, size_t n) {
      HttpReq* r = (HttpReq*)p->data;
      r->in_value = true;
      r->headers.back().second.append(at, n); return 0;
    };
    st.on_headers_complete = [](http_parser* p) { ((HttpReq*)p->data)->headers_done = true; return 0; };
    p.data = &r;
    r.consumed = http_parser_execute(&p, &st, in.data(), in.size());
    enum http_errno e = HTTP_PARSER_ERRNO(&p);
    if (e != HPE_OK) r.error = http_errno_description(e);
    r.method = http_method_str((enum http_method)p.method);
    r.major = p.http_major; r.minor = p.http_minor;
    std::string j = "{\"complete\":" + std::string(r.headers_done ? "true" : "false")
      + ",\"error\":" + json_str(r.error) + ",\"method\":" + json_str(r.method) + ",\"url\":" + json_str(r.url)
      + ",\"httpVersion\":" + json_str(std::to_string(r.major) + "." + std::to_string(r.minor))
      + ",\"consumed\":" + std::to_string(r.consumed) + ",\"headers\":[";
    for (size_t i = 0; i < r.headers.size(); i++) {
      if (i) j += ",";
      j += "[" + json_str(r.headers[i].first) + "," + json_str(r.headers[i].second) + "]";
    }
    return NRes::ret(S.str(j + "]}"));
  }));
  S.set_global("__exit", S.native("__exit", [](State& S, const CallArgs& a, void*) {
    std::fflush(stdout); std::fflush(stderr);
    std::_Exit((int)num(S, a[0]));
    return NRes::ret();
  }));

  Result r = S.exec(prelude, "prelude.js");
  if (r.status == Result::Error) { std::fprintf(stderr, "prelude: %s: %s\n", r.exc_type.c_str(), r.message.c_str()); return 1; }
  std::string abs = fs::absolute(argv[2]).string();
  S.set_global("__entry", S.str(abs));
  r = S.exec("__main(__entry);", "main.js");
  if (r.status == Result::Error) { fatal(r); return 1; }
  uv_run(L, UV_RUN_DEFAULT);
  if (g_exit >= 0) return g_exit;
  Value proc = S.get_global("process"), code;
  if (S.get(proc, "exitCode", &code) && code.is_number()) return (int)code.n;
  return 0;
}
