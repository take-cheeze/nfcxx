// The process with the Ruby parts: two pipes, one JSON object a line (scripts/nfcxx-nix-host.rb is the other end).
#include "helper.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

#include "eval.hpp"

Str toolPath;
bool helperApart = false;
std::map<Str, HelperOp> helperOps;

namespace {
struct HelperProcess {
  pid_t pid = -1;
  int in = -1, out = -1;   // from it, to it
  Str buf;
  std::exception_ptr failure;   // of the last request of the helper's that failed
  void start() {
    Str scripts = dirName(dirName(toolPath)) + "/scripts", path = scripts + "/nfcxx-nix-helper";
    // (a tool that is installed in the host's /nix/store: that is beside ours for the helper, which showHostStore arranges below)
    if (!exists(path) && !(hostHasStore && startsWith(path, "/nix/") && exists("/.host-nix" + path.substr(4)))) throw Error("'" + path + "' is missing: nfcnix runs from the build directory of a checkout");
    int q[2], a[2];
    if (pipe2(q, O_CLOEXEC) < 0 || pipe2(a, O_CLOEXEC) < 0) sysErr("creating a pipe");
    Str r = std::to_string(a[0]), w = std::to_string(q[1]);
    fflush(stdout);
    pid = fork();
    if (pid < 0) sysErr("starting '" + path + "'");
    if (!pid) {
      fcntl(a[0], F_SETFD, 0), fcntl(q[1], F_SETFD, 0);
      signal(SIGPIPE, SIG_DFL);
      if (helperApart) setpgid(0, 0);
      showHostStore();
      execl(path.c_str(), path.c_str(), r.c_str(), w.c_str(), nullptr);
      logMsg("error: cannot run '" + path + "': " + strerror(errno));
      _exit(127);
    }
    close(q[1]), close(a[0]);
    in = q[0], out = a[1];
    Json hello = Json::object();
    hello["store"] = storeRoot, hello["tool"] = toolPath, hello["scripts"] = scripts;
    send(hello);
  }
  void send(const Json &j) {
    fflush(stdout);   // the helper may write next
    sendLine(j.dump());
  }
  void sendLine(Str s) {
    s += '\n';
    for (size_t o = 0; o < s.size();) {
      ssize_t n = write(out, s.data() + o, s.size() - o);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) return;   // it has ended: receive() tells
      o += (size_t)n;
    }
  }
  Json receive() {
    size_t seen = 0;
    for (;;) {
      if (size_t e = buf.find('\n', seen); e != Str::npos) {
        Json j = Json::parse(std::string_view(buf).substr(0, e));
        buf.erase(0, e + 1);
        return j;
      }
      seen = buf.size();
      char b[65536];
      ssize_t n = read(in, b, sizeof b);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) throw Error("the Ruby part of nfcxx nix has ended (status " + std::to_string(end()) + ")");
      buf.append(b, (size_t)n);
    }
  }
  int end() {
    if (pid < 0) return 0;
    close(in), close(out);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    pid = -1, buf.clear();
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
  }
  Str serve(const Json &q) {
    Json a = Json::object();
    auto op = helperOps.find(q.str("op"));
    if (op == helperOps.end()) throw Error("unknown request '" + q.str("op") + "' of the Ruby part of nfcxx nix");
    try {
      a["answer"] = op->second(q);
      return a.dump();
    } catch (Error &) {
      if (pid < 0) throw;   // the helper itself has ended
      failure = std::current_exception();
      return "{\"failed\":true}";
    }
  }
};
HelperProcess helper;
}  // namespace

Json helperCall(const Str &what, Json args) {
  parentOnly();
  if (helper.pid < 0) helper.start();
  args["call"] = what;
  helper.send(args);
  for (;;) {
    Json m = helper.receive();
    if (m.get("op")) {
      fflush(stdout), helper.sendLine(helper.serve(m));
      continue;
    }
    if (auto *r = m.get("return")) return *r;
    auto &trace = m.get("trace")->a;
    try {
      if (!m.get("failed")) throw Error(m.str("error"));
      std::rethrow_exception(std::exchange(helper.failure, nullptr));
    } catch (EvalError &e) {
      for (auto &t : trace) e.trace.push_back(t.s);
      throw;
    } catch (Error &e) {
      if (trace.empty()) throw;
      Str s = e.what();
      for (auto &t : trace) s += "\n       … " + t.s;
      throw Error(s);
    }
  }
}
void helperEnd() { helper.end(); }
