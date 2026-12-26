// The download process and its clients (web.hpp). Its loop never waits for one transfer: a reader that is slow pauses its own only.
#include "web.hpp"
#include "build.hpp"

#include <curl/curl.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <list>
#include <memory>

const char *const webProgram = "\1web";

namespace {
// --- messages: numbers and strings with their lengths ---
struct Pack {
  Str s;
  Pack &put(uint64_t n) { return s.append((const char *)&n, sizeof n), *this; }
  Pack &put(const Str &x) { return put(x.size()), s += x, *this; }
  Pack &put(const Strs &l) {
    put(l.size());
    for (auto &x : l) put(x);
    return *this;
  }
};
struct Unpack {
  const Str &s;
  size_t at = 0;
  uint64_t num() {
    uint64_t n;
    if (s.size() - at < sizeof n) throw Error("the download process ended early");
    memcpy(&n, s.data() + at, sizeof n), at += sizeof n;
    return n;
  }
  Str str() {
    uint64_t n = num();
    if (s.size() - at < n) throw Error("the download process ended early");
    at += n;
    return s.substr(at - n, n);
  }
  Strs strs() {
    Strs l(num());
    for (auto &x : l) x = str();
    return l;
  }
};
// what counts for all requests of a message
struct Settings {
  int connect = 15, attempts = 5, connections = 25;
  bool http2 = true;
  Str netrc, ca, agent;
  int stall = 300;            // seconds without a byte
  uint64_t speed = 0;         // KiB a second of one transfer; 0: no limit
};
void put(Pack &p, const WebReq &r) {
  p.put(r.url).put(hostPath(r.output)).put(hostPath(r.upload)).put(r.post ? 1 : 0).put(r.post.value_or("")).put(r.headers).put(r.user).put(r.sigv4);
  p.put(r.head).put(r.fail).put(r.wantHeaders).put(r.refused).put((uint64_t)r.redirects).put(r.atRedirects).put(r.maxSize).put((uint64_t)r.stall).put(r.netrc);
}
WebReq getReq(Unpack &u) {
  WebReq r;
  r.url = u.str(), r.output = u.str(), r.upload = u.str();
  bool post = u.num();
  Str body = u.str();
  if (post) r.post = body;
  r.headers = u.strs(), r.user = u.str(), r.sigv4 = u.str();
  r.head = u.num(), r.fail = u.num(), r.wantHeaders = u.num(), r.refused = u.num(), r.redirects = (int)u.num(), r.atRedirects = u.num();
  r.maxSize = u.num(), r.stall = (int)u.num(), r.netrc = u.num();
  return r;
}

// --- the process ---
using Clock = std::chrono::steady_clock;
constexpr size_t atOnce = 64;   // of one message: the others wait here, so that no transfer waits long for a connection inside libcurl

struct Batch;
struct Xfer {
  WebReq r;
  Batch *batch = nullptr;
  WebAnswer a;
  CURL *h = nullptr;
  curl_slist *headers = nullptr;
  char err[CURL_ERROR_SIZE] = {};
  int file = -1;              // the output's or the upload's
  Str pending;                // for the reader's pipe, which is full
  uint64_t given = 0, skip = 0;
  bool first = true, paused = false, gone = false, over = false;
  Str broken;                 // our own error, that of writing a file
  int tries = 0;
  Clock::time_point at;       // the next try
};
struct Batch {
  Settings s;
  int body = -1, answers = -1;
  std::vector<std::unique_ptr<Xfer>> all;
  size_t next = 0, active = 0, left = 0;
  ~Batch() {
    if (body >= 0) close(body);
    if (answers >= 0) close(answers);
  }
};

struct Server {
  // many small files share a connection by HTTP/2; an archive has one for itself, as one connection for all is slower than its line on many ways
  CURLM *shared = curl_multi_init(), *own = curl_multi_init();
  Server() { curl_multi_setopt(own, CURLMOPT_MAX_CONCURRENT_STREAMS, 1L); }
  CURLM *multi(const Xfer &x) const { return x.batch->body < 0 ? shared : own; }
  std::list<std::unique_ptr<Batch>> batches;
  std::vector<Xfer *> waiting;   // for their next try

  // gives PENDING to the reader; false when the pipe is full
  static bool flush(Xfer &x) {
    while (!x.pending.empty()) {
      ssize_t n = write(x.batch->body, x.pending.data(), x.pending.size());
      if (n > 0) x.pending.erase(0, (size_t)n);
      else if (errno == EAGAIN) return false;
      else if (errno != EINTR) {
        x.gone = true, x.pending.clear();   // nobody reads
        return true;
      }
    }
    return true;
  }
  static size_t onBody(char *p, size_t, size_t n, void *arg) {
    Xfer &x = *(Xfer *)arg;
    const size_t all = n;
    if (x.first) {
      x.first = false;
      long status = 0;
      curl_easy_getinfo(x.h, CURLINFO_RESPONSE_CODE, &status);
      x.skip = status == 206 ? 0 : x.given;   // a server that does not know ranges starts again
    }
    if (x.batch->body < 0) {
      if (x.r.output.empty()) return all;
      if (x.file < 0 && !openOutput(x)) return CURL_WRITEFUNC_ERROR;
      while (n) {
        ssize_t w = write(x.file, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0) return x.broken = "writing '" + x.r.output + "': " + strerror(errno), CURL_WRITEFUNC_ERROR;
        p += w, n -= (size_t)w;
      }
      return all;
    }
    if (!x.pending.empty() && !flush(x)) return x.paused = true, CURL_WRITEFUNC_PAUSE;
    if (x.gone) return CURL_WRITEFUNC_ERROR;
    size_t s = (size_t)std::min<uint64_t>(x.skip, n);
    x.skip -= s, p += s, n -= s, x.given += n;
    while (n) {
      ssize_t w = write(x.batch->body, p, n);
      if (w > 0) p += w, n -= (size_t)w;
      else if (errno == EAGAIN) break;
      else if (errno != EINTR) return x.gone = true, CURL_WRITEFUNC_ERROR;
    }
    x.pending.assign(p, n);
    return all;
  }
  static bool openOutput(Xfer &x) {
    x.file = open(x.r.output.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (x.file < 0) x.broken = "creating '" + x.r.output + "': " + strerror(errno);
    return x.file >= 0;
  }
  static size_t onHeader(char *p, size_t, size_t n, void *arg) { return ((Xfer *)arg)->a.headers.append(p, n), n; }
  static size_t onRead(char *p, size_t, size_t n, void *arg) {
    ssize_t k;
    while ((k = read(((Xfer *)arg)->file, p, n)) < 0 && errno == EINTR) {}
    return k < 0 ? CURL_READFUNC_ABORT : (size_t)k;
  }
  static int onSeek(void *arg, curl_off_t to, int from) { return lseek(((Xfer *)arg)->file, to, from) < 0 ? CURL_SEEKFUNC_FAIL : CURL_SEEKFUNC_OK; }

  void start(Xfer &x) {
    const WebReq &r = x.r;
    const Settings &s = x.batch->s;
    x.h = curl_easy_init(), x.a = {}, x.err[0] = 0, x.first = true, x.paused = false, x.broken.clear(), x.tries++;
    if (!x.h) return finish(x, CURLE_OUT_OF_MEMORY);
    auto set = [&](CURLoption o, auto v) { curl_easy_setopt(x.h, o, v); };
    set(CURLOPT_PRIVATE, &x), set(CURLOPT_ERRORBUFFER, x.err), set(CURLOPT_NOSIGNAL, 1L), set(CURLOPT_URL, r.url.c_str());
    set(CURLOPT_USERAGENT, ("nfcxx-nix" + (s.agent.empty() ? "" : " " + s.agent)).c_str()), set(CURLOPT_PROTOCOLS_STR, "http,https,ftp,file"), set(CURLOPT_REDIR_PROTOCOLS_STR, "http,https,ftp");
    set(CURLOPT_HTTP_VERSION, (long)(s.http2 ? CURL_HTTP_VERSION_2TLS : CURL_HTTP_VERSION_1_1)), set(CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    set(CURLOPT_CONNECTTIMEOUT, (long)s.connect), set(CURLOPT_LOW_SPEED_LIMIT, 1L), set(CURLOPT_LOW_SPEED_TIME, (long)(r.stall ? r.stall : s.stall));
    if (s.speed) set(CURLOPT_MAX_RECV_SPEED_LARGE, (curl_off_t)std::min<uint64_t>(s.speed, INT64_MAX >> 10) << 10);
    set(CURLOPT_FAILONERROR, (long)r.fail), set(CURLOPT_FOLLOWLOCATION, (long)(r.redirects > 0 || r.atRedirects)), set(CURLOPT_MAXREDIRS, (long)r.redirects);
    set(CURLOPT_WRITEFUNCTION, onBody), set(CURLOPT_WRITEDATA, &x), set(CURLOPT_BUFFERSIZE, 256L * 1024);
    if (!s.ca.empty()) set(CURLOPT_CAINFO, s.ca.c_str());
    if (r.netrc && !s.netrc.empty()) set(CURLOPT_NETRC, (long)CURL_NETRC_OPTIONAL), set(CURLOPT_NETRC_FILE, s.netrc.c_str());
    if (r.wantHeaders) set(CURLOPT_HEADERFUNCTION, onHeader), set(CURLOPT_HEADERDATA, &x);
    if (r.maxSize) set(CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)r.maxSize);
    if (!r.user.empty()) set(CURLOPT_USERPWD, r.user.c_str());
    if (!r.sigv4.empty()) set(CURLOPT_AWS_SIGV4, r.sigv4.c_str());
    // the rest of a body that broke off; a signed request would have to sign this
    if (x.given && r.sigv4.empty()) set(CURLOPT_RANGE, (std::to_string(x.given) + "-").c_str());
    for (auto &l : r.headers) x.headers = curl_slist_append(x.headers, l.c_str());
    if (x.headers) set(CURLOPT_HTTPHEADER, x.headers);
    if (r.head) set(CURLOPT_NOBODY, 1L);
    if (r.post) set(CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)r.post->size()), set(CURLOPT_POSTFIELDS, r.post->data());
    if (!r.upload.empty()) {
      x.file = open(r.upload.c_str(), O_RDONLY | O_CLOEXEC);
      if (x.file < 0) return x.broken = "opening '" + r.upload + "': " + strerror(errno), finish(x, CURLE_READ_ERROR);
      set(CURLOPT_UPLOAD, 1L), set(CURLOPT_READFUNCTION, onRead), set(CURLOPT_READDATA, &x), set(CURLOPT_SEEKFUNCTION, onSeek), set(CURLOPT_SEEKDATA, &x);
      set(CURLOPT_INFILESIZE_LARGE, (curl_off_t)lseek(x.file, 0, SEEK_END));
      lseek(x.file, 0, SEEK_SET);
    }
    curl_multi_setopt(multi(x), CURLMOPT_MAX_TOTAL_CONNECTIONS, (long)s.connections);
    if (CURLMcode c = curl_multi_add_handle(multi(x), x.h)) x.broken = curl_multi_strerror(c), finish(x, CURLE_FAILED_INIT);
  }

  // is it worth another try?
  static bool passes(const Xfer &x, int code, long status) {
    if (x.gone || !x.broken.empty() || x.tries >= x.batch->s.attempts) return false;
    switch (code) {
      case CURLE_OK:
      case CURLE_HTTP_RETURNED_ERROR:
        return status == 408 || status == 429 || status == 500 || (status >= 502 && status <= 504) || status == 522 || status == 524;
      case CURLE_COULDNT_CONNECT: return x.r.refused;
      case CURLE_OPERATION_TIMEDOUT:
      case CURLE_COULDNT_RESOLVE_HOST:
      case CURLE_COULDNT_RESOLVE_PROXY:
      case CURLE_GOT_NOTHING:
      case CURLE_SEND_ERROR:
      case CURLE_RECV_ERROR:
      case CURLE_PARTIAL_FILE:
      case CURLE_HTTP2:
      case CURLE_HTTP2_STREAM: return true;
      default: return false;
    }
  }
  void finish(Xfer &x, int code) {
    curl_off_t after = 0;
    if (x.h) {
      char *s = nullptr;
      curl_easy_getinfo(x.h, CURLINFO_RESPONSE_CODE, &x.a.status);
      if (!curl_easy_getinfo(x.h, CURLINFO_EFFECTIVE_URL, &s) && s) x.a.url = s;
      s = nullptr;
      if (!curl_easy_getinfo(x.h, CURLINFO_REDIRECT_URL, &s) && s) x.a.redirect = s;
      curl_easy_getinfo(x.h, CURLINFO_RETRY_AFTER, &after);
      curl_multi_remove_handle(multi(x), x.h), curl_easy_cleanup(x.h), x.h = nullptr;
    }
    curl_slist_free_all(x.headers), x.headers = nullptr;
    bool again = passes(x, code, x.a.status);
    if (!again && !code && x.file < 0 && x.r.upload.empty() && !x.r.output.empty() && !openOutput(x)) code = CURLE_WRITE_ERROR;   // an empty body
    if (x.file >= 0 && close(x.file) < 0 && x.r.upload.empty() && !code) x.broken = "writing '" + x.r.output + "': " + strerror(errno), code = CURLE_WRITE_ERROR;
    x.file = -1;
    if (again) {
      // 1, 2, 4... seconds, or what the server says
      x.at = Clock::now() + std::chrono::seconds(std::clamp<long>(after, 1L << std::min(x.tries - 1, 6), 600));
      waiting.push_back(&x);
      return;
    }
    x.a.code = code;
    if (code)
      x.a.error = !x.broken.empty() ? x.broken : code == CURLE_HTTP_RETURNED_ERROR ? "HTTP error " + std::to_string(x.a.status)
                  : x.err[0] ? trim(x.err) : curl_easy_strerror((CURLcode)code);
    x.over = true, x.batch->active--, x.batch->left--;
  }

  void accept(int sock) {
    for (;;) {
      int fds[3];
      char ctl[CMSG_SPACE(sizeof fds)], c;
      iovec io{&c, 1};
      msghdr h{};
      h.msg_iov = &io, h.msg_iovlen = 1, h.msg_control = ctl, h.msg_controllen = sizeof ctl;
      ssize_t n = recvmsg(sock, &h, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && errno == EAGAIN) return;
      if (n <= 0) _exit(0);   // the agent ended
      cmsghdr *k = CMSG_FIRSTHDR(&h);
      if (!k || k->cmsg_len != CMSG_LEN(sizeof fds)) continue;
      memcpy(fds, CMSG_DATA(k), sizeof fds);
      auto b = std::make_unique<Batch>();
      Str msg;
      char buf[65536];
      for (ssize_t r; (r = pread(fds[0], buf, sizeof buf, (off_t)msg.size())) > 0;) msg.append(buf, (size_t)r);
      close(fds[0]);
      b->body = fds[1], b->answers = fds[2];
      Unpack u{msg};
      bool body = u.num();
      if (!body) close(b->body), b->body = -1;
      else fcntl(b->body, F_SETFL, O_NONBLOCK), fcntl(b->body, F_SETPIPE_SZ, 1 << 20);
      Settings &s = b->s;
      s.connect = (int)u.num(), s.attempts = (int)u.num(), s.connections = (int)u.num(), s.http2 = u.num(), s.netrc = u.str(), s.ca = u.str();
      s.agent = u.str(), s.stall = (int)u.num(), s.speed = u.num();
      for (uint64_t i = u.num(); i; i--) {
        b->all.push_back(std::make_unique<Xfer>());
        b->all.back()->r = getReq(u), b->all.back()->batch = b.get();
      }
      b->left = b->all.size();
      batches.push_back(std::move(b));
    }
  }
  static void answer(Batch &b) {
    Pack p;
    for (auto &x : b.all) p.put((uint64_t)x->a.code).put((uint64_t)x->a.status).put(x->a.url).put(x->a.redirect).put(x->a.headers).put(x->a.error);
    for (size_t at = 0; at < p.s.size();) {
      ssize_t n = write(b.answers, p.s.data() + at, p.s.size() - at);
      if (n > 0) at += (size_t)n;
      else if (errno != EINTR) break;
    }
  }

  [[noreturn]] void run(int sock) {
    std::vector<curl_waitfd> fds;
    std::vector<Xfer *> full;
    for (;;) {
      // what can start
      auto now = Clock::now();
      for (size_t i = 0; i < waiting.size();)
        if (waiting[i]->at <= now) {
          Xfer *x = waiting[i];
          waiting.erase(waiting.begin() + (long)i);
          start(*x);
        } else i++;
      for (auto &b : batches)
        while (b->next < b->all.size() && b->active < atOnce) b->active++, start(*b->all[b->next++]);
      bool ended = false;
      for (CURLM *m : {shared, own}) {
        int n;
        curl_multi_perform(m, &n);
        while (CURLMsg *msg = curl_multi_info_read(m, &n))
          if (msg->msg == CURLMSG_DONE) {
            Xfer *x;
            CURLcode code = msg->data.result;
            curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &x);
            finish(*x, code), ended = true;
          }
      }
      std::erase_if(batches, [](auto &b) {
        if (b->left || (b->body >= 0 && !flush(*b->all[0]))) return false;
        answer(*b);
        return true;
      });
      int wait = ended ? 0 : 60000;
      now = Clock::now();
      for (auto *x : waiting) wait = std::min(wait, (int)std::clamp<long>(std::chrono::duration_cast<std::chrono::milliseconds>(x->at - now).count() + 1, 0, 60000));
      fds.assign(1, {sock, CURL_WAIT_POLLIN, 0}), full.clear();
      for (auto &b : batches)
        if (b->body >= 0 && !b->all[0]->pending.empty()) fds.push_back({b->body, CURL_WAIT_POLLOUT, 0}), full.push_back(b->all[0].get());
      // SHARED is waited for by libcurl, OWN by its descriptors and its next time
      long next = -1;
      curl_multi_timeout(own, &next);
      if (next >= 0) wait = std::min<int>(wait, (int)std::min(next, 60000L));
      unsigned n = 0;
      curl_multi_waitfds(own, nullptr, 0, &n);
      const size_t ours = fds.size();
      fds.resize(ours + n);
      if (curl_multi_waitfds(own, fds.data() + ours, n, &n)) wait = std::min(wait, 10);
      fds.resize(ours + n);
      curl_multi_poll(shared, fds.data(), (unsigned)fds.size(), wait, nullptr);
      for (auto *x : full)
        if (flush(*x) && x->paused && x->h) x->paused = false, curl_easy_pause(x->h, CURLPAUSE_CONT);
      accept(sock);
    }
  }
};

// --- the clients ---
// asks for REQS; the answers come on the pipe that this gives, the body of the one request on BODY
int ask(const std::vector<WebReq> &reqs, int body) {
  Pack p;
  for (unsigned char c : conf.text("user-agent-suffix"))
    if (c < 32) throw Error("invalid character in 'user-agent-suffix'");
  p.put(body >= 0).put((uint64_t)conf.connectTimeout).put((uint64_t)conf.attempts).put((uint64_t)conf.connections).put(conf.http2);
  p.put(!conf.netrcFile.empty() && access(conf.netrcFile.c_str(), R_OK) == 0 ? conf.netrcFile : "").put(conf.caFile);
  p.put(conf.text("user-agent-suffix")).put(std::min<uint64_t>(conf.num("stalled-download-timeout"), 86400)).put(conf.num("download-speed")).put(reqs.size());
  for (auto &r : reqs) {
    for (auto *s : {&r.url, &r.user})
      for (unsigned char c : *s)
        if (c < 32) throw Error("invalid character in a URL or a credential");
    for (auto &h : r.headers)
      for (unsigned char c : h)
        if (c < 32 && c != '\t') throw Error("invalid character in a header");
    put(p, r);
  }
  int f = memfd_create("web", MFD_CLOEXEC), a[2];
  if (f < 0) sysErr("creating a file in memory");
  for (size_t at = 0; at < p.s.size();) {
    ssize_t n = write(f, p.s.data() + at, p.s.size() - at);
    if (n < 0 && errno != EINTR) close(f), sysErr("writing a request");
    if (n > 0) at += (size_t)n;
  }
  if (pipe2(a, O_CLOEXEC) < 0) close(f), sysErr("creating a pipe");
  try {
    webStart(f, body >= 0 ? body : a[1], a[1]);
  } catch (Error &) {
    close(f), close(a[0]), close(a[1]);
    throw;
  }
  close(f), close(a[1]);
  return a[0];
}
Str readAll(int fd) {
  Str r;
  char b[65536];
  for (ssize_t n; (n = read(fd, b, sizeof b)) > 0 || (n < 0 && errno == EINTR);)
    if (n > 0) r.append(b, (size_t)n);
  return r;
}
WebAnswer getAnswer(Unpack &u) {
  WebAnswer a;
  a.code = (int)u.num(), a.status = (long)u.num(), a.url = u.str(), a.redirect = u.str(), a.headers = u.str(), a.error = u.str();
  return a;
}
}  // namespace

void webServe(int sock) {
  signal(SIGPIPE, SIG_IGN);
  curl_global_init(CURL_GLOBAL_DEFAULT);
  try {
    Server().run(sock);
  } catch (std::exception &e) {
    fprintf(stderr, "nfcxx nix: the download process: %s\n", e.what());
  }
  _exit(1);
}

std::vector<WebAnswer> webRun(const std::vector<WebReq> &reqs) {
  std::vector<WebAnswer> r;
  if (reqs.empty()) return r;
  std::vector<std::unique_ptr<Watched>> seen;
  if (watch)
    for (auto &q : reqs)
      if (!startsWith(q.url, "file://")) seen.push_back(std::make_unique<Watched>(BuildWatch::transfer, (q.upload.empty() ? "downloading '" : "uploading '") + q.url + "'", Strs{q.url}));
  int fd = ask(reqs, -1);
  Str s = readAll(fd);
  close(fd);
  Unpack u{s};
  for (size_t i = 0; i < reqs.size(); i++) r.push_back(getAnswer(u));
  return r;
}
WebAnswer webRun(const WebReq &r) { return webRun(std::vector<WebReq>{r})[0]; }

WebPipe::WebPipe(const WebReq &r) {
  // A file is read here: libcurl gives all of one at once, and what a paused reader has not taken by then is lost. (An error is libcurl's to tell.)
  if (startsWith(r.url, "file:///")) {
    struct stat st;
    fd = open(percentDecode(r.url.substr(7)).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode)) return;
    if (fd >= 0) close(fd), fd = -1;
  }
  int p[2];
  if (pipe2(p, O_CLOEXEC) < 0) sysErr("creating a pipe");
  try {
    answers = ask({r}, p[1]);
  } catch (Error &) {
    close(p[0]), close(p[1]);
    throw;
  }
  close(p[1]);
  fd = p[0];
}
WebAnswer WebPipe::wait() {
  if (fd >= 0) close(fd), fd = -1;
  if (answers < 0) return {};   // a file
  Str s = readAll(answers);
  close(answers), answers = -1;
  Unpack u{s};
  return getAnswer(u);
}
WebPipe::~WebPipe() {
  if (fd >= 0) close(fd);
  if (answers >= 0) close(answers);
}
