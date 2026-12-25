// The host agent and the private /nix (docs/notes/nix.md, "Namespace").
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "helper.hpp"
#include "web.hpp"

extern char **environ;
Str storeRoot;
bool hostHasStore = false;
static int agentSock = -1;

Str hostPath(const Str &p) { return p == "/nix" || startsWith(p, "/nix/") ? storeRoot + p : p; }

// --- requests: cwd, argv and environment additions as NUL-ended strings with counts; fds: stdin, stdout, stderr, status ---
static void put(Str &m, const Str &s) { (m += s) += '\0'; }

// the download process, started for its first request; the agent never waits for it
static int webSock = -1;
static void agentWeb(int agent, int *fds) {
  for (int tries = 0; tries < 2; tries++) {
    if (webSock < 0) {
      int sv[2];
      if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) return;
      pid_t parent = getpid(), pid = fork();
      if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(0);
        close(agent), close(sv[0]);
        for (int k = 0; k < 4; k++) close(fds[k]);
        // the terminal's signals are for the command, which ends this process; and who reads the command's output does not wait for it
        signal(SIGINT, SIG_IGN), signal(SIGQUIT, SIG_IGN);
        for (int s : {SIGTERM, SIGHUP, SIGUSR1, SIGUSR2}) signal(s, SIG_DFL);
        int null = open("/dev/null", O_RDWR | O_CLOEXEC);
        dup2(null, 0), dup2(null, 1);
        webServe(sv[1]);
      }
      close(sv[1]);
      if (pid < 0) return (void)close(sv[0]);
      webSock = sv[0];
    }
    char c = 0, ctl[CMSG_SPACE(3 * sizeof(int))] = {};
    iovec io{&c, 1};
    msghdr h{};
    h.msg_iov = &io, h.msg_iovlen = 1, h.msg_control = ctl, h.msg_controllen = sizeof ctl;
    cmsghdr *m = CMSG_FIRSTHDR(&h);
    m->cmsg_level = SOL_SOCKET, m->cmsg_type = SCM_RIGHTS, m->cmsg_len = CMSG_LEN(3 * sizeof(int));
    memcpy(CMSG_DATA(m), fds, 3 * sizeof(int));
    ssize_t r;
    while ((r = sendmsg(webSock, &h, MSG_NOSIGNAL)) < 0 && errno == EINTR) {}
    if (r > 0) return;
    close(webSock), webSock = -1;   // it died: a new one
  }
}

static void agentHandle(int agent, const Str &msg, int *fds) {
  Strs f = splitStr(msg, '\0');
  size_t i = 0, n = (size_t)std::stoul(f[i++]);
  Str cwd = f[i++];
  Strs argv(f.begin() + (long)i, f.begin() + (long)(i + n));
  i += n;
  if (argv[0] == webProgram) {
    agentWeb(agent, fds);
    for (int k = 0; k < 4; k++) close(fds[k]);
    return;
  }
  pid_t pid = fork();
  if (pid == 0) {
    signal(SIGCHLD, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
    pid_t p = fork();
    if (p == 0) {
      for (int k = 0; k < 3; k++) dup2(fds[k], k);
      for (int k = 0; k < 4; k++) close(fds[k]);
      if (!cwd.empty() && chdir(cwd.c_str()) < 0) _exit(126);
      for (; i + 1 < f.size(); i += 2) setenv(f[i].c_str(), f[i + 1].c_str(), 1);
      std::vector<char *> a;
      for (auto &x : argv) a.push_back(x.data());
      a.push_back(nullptr);
      execvp(a[0], a.data());
      dprintf(2, "%s: %s\n", a[0], strerror(errno));
      _exit(127);
    }
    for (int k = 0; k < 3; k++) close(fds[k]);
    int st = 0;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    if (write(fds[3], &code, sizeof code) < 0) _exit(1);
    _exit(0);
  }
  for (int k = 0; k < 4; k++) close(fds[k]);
}

// the parent: serves requests until the child ends, then ends with the child's status
[[noreturn]] static void agentLoop(int sock, pid_t child) {
  signal(SIGCHLD, SIG_DFL);
  static pid_t target;
  target = child;
  for (int s : {SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGUSR1, SIGUSR2}) {
    struct sigaction a{};
    a.sa_flags = SA_SIGINFO;
    a.sa_sigaction = [](int sig, siginfo_t *i, void *) {
      if (i->si_code != SI_KERNEL || sig == SIGHUP || sig == SIGTERM) kill(target, sig);   // the terminal's own reach the child too
    };
    sigaction(s, &a, nullptr);
  }
  std::vector<char> buf(1 << 20);
  int st = 0;
  bool ended = false;
  for (;;) {
    int fds[4];
    char ctl[CMSG_SPACE(sizeof fds)];
    iovec io{buf.data(), buf.size()};
    msghdr m{};
    m.msg_iov = &io, m.msg_iovlen = 1, m.msg_control = ctl, m.msg_controllen = sizeof ctl;
    ssize_t n = recvmsg(sock, &m, MSG_CMSG_CLOEXEC);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    cmsghdr *c = CMSG_FIRSTHDR(&m);
    if (!c || c->cmsg_len != CMSG_LEN(sizeof fds)) continue;
    memcpy(fds, CMSG_DATA(c), sizeof fds);
    agentHandle(sock, Str(buf.data(), (size_t)n), fds);
    int w;
    for (pid_t p; (p = waitpid(-1, &w, WNOHANG)) > 0;)   // the finished requests' processes
      if (p == child) st = w, ended = true;
  }
  if (webSock >= 0) close(webSock);
  while (!ended) {
    pid_t p = waitpid(child, &st, 0);
    if (p == child) break;
    if (p < 0 && errno != EINTR) _exit(1);
  }
  if (WIFSIGNALED(st)) {
    signal(WTERMSIG(st), SIG_DFL);
    raise(WTERMSIG(st));
  }
  _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
}

static int startHost(const Strs &argv, const RunOpts &o, int in, int out, int err) {
  parentOnly();
  Str m;
  put(m, std::to_string(argv.size()));
  put(m, o.cwd.empty() ? "" : hostPath(o.cwd));
  for (auto &a : argv) put(m, a);
  for (auto &[k, v] : o.env) put(m, k), put(m, v);
  int sp[2];
  if (pipe2(sp, O_CLOEXEC) < 0) sysErr("creating a pipe");
  int fds[4] = {in, out, err, sp[1]};
  char ctl[CMSG_SPACE(sizeof fds)] = {};
  iovec io{m.data(), m.size()};
  msghdr h{};
  h.msg_iov = &io, h.msg_iovlen = 1, h.msg_control = ctl, h.msg_controllen = sizeof ctl;
  cmsghdr *c = CMSG_FIRSTHDR(&h);
  c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof fds);
  memcpy(CMSG_DATA(c), fds, sizeof fds);
  ssize_t r;
  while ((r = sendmsg(agentSock, &h, MSG_NOSIGNAL)) < 0 && errno == EINTR) {}
  close(sp[1]);
  if (r < 0) {
    close(sp[0]);
    sysErr("asking the host agent to run '" + argv[0] + "'");
  }
  return sp[0];
}
static int readStatus(int fd) {
  int code = 1;
  ssize_t n;
  while ((n = read(fd, &code, sizeof code)) < 0 && errno == EINTR) {}
  close(fd);
  return n == sizeof code ? code : 1;
}

void webStart(int request, int body, int answers) { close(startHost({webProgram}, {}, request, body, answers)); }

RunResult hostTry(const Strs &argv, const RunOpts &o) {
  RunResult r;
  int in[2], out[2] = {-1, -1}, err[2] = {-1, -1};
  int outFd, errFd = 2;
  if (o.input.empty()) {
    in[0] = open("/dev/null", O_RDONLY | O_CLOEXEC);
    in[1] = -1;
  } else if (pipe2(in, O_CLOEXEC) < 0) sysErr("creating a pipe");
  if (o.stdoutFile.empty()) {
    if (pipe2(out, O_CLOEXEC) < 0) sysErr("creating a pipe");
    outFd = out[1];
  } else if ((outFd = open(o.stdoutFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666)) < 0)
    sysErr("creating '" + o.stdoutFile + "'");
  if (!o.inheritErr) {
    if (pipe2(err, O_CLOEXEC) < 0) sysErr("creating a pipe");
    errFd = err[1];
  }
  int st = startHost(argv, o, in[0], outFd, errFd);
  close(in[0]);
  close(outFd);
  if (!o.inheritErr) close(errFd);
  size_t off = 0;
  char b[65536];
  while (out[0] >= 0 || err[0] >= 0 || in[1] >= 0) {
    pollfd p[3] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}, {in[1], POLLOUT, 0}};
    if (poll(p, 3, -1) < 0) {
      if (errno == EINTR) continue;
      break;
    }
    auto drain = [&](int &fd, Str &to) {
      ssize_t n = read(fd, b, sizeof b);
      if (n > 0) to.append(b, (size_t)n);
      else if (n == 0 || errno != EINTR) close(fd), fd = -1;
    };
    if (p[0].revents) drain(out[0], r.out);
    if (p[1].revents) drain(err[0], r.err);
    if (p[2].revents) {
      ssize_t n = write(in[1], o.input.data() + off, std::min<size_t>(o.input.size() - off, 4096));
      if (n > 0) off += (size_t)n;
      if ((n < 0 && errno != EINTR) || off == o.input.size()) close(in[1]), in[1] = -1;
    }
  }
  r.status = readStatus(st);
  return r;
}
Str hostRun(const Strs &argv, const RunOpts &o) {
  RunResult r = hostTry(argv, o);
  if (r.status) throw Error("program '" + joinStr(" ", argv).substr(0, 300) + "' failed with exit code " + std::to_string(r.status) +
                            (r.err.empty() ? "" : ":\n" + trim(r.err)));
  return r.out;
}
int hostTerminal(const Strs &argv) {
  fflush(stdout);
  return readStatus(startHost(argv, {}, 0, 1, 2));
}
HostPipe::HostPipe(const Strs &argv, int stdinFd, int errFd) {
  int p[2];
  if (pipe2(p, O_CLOEXEC) < 0) sysErr("creating a pipe");
  int in = stdinFd >= 0 ? stdinFd : open("/dev/null", O_RDONLY | O_CLOEXEC);
  statusFd = startHost(argv, {}, in, p[1], errFd);
  if (stdinFd < 0) close(in);
  close(p[1]);
  fd = p[0];
}
int HostPipe::wait() {
  if (fd >= 0) close(fd), fd = -1;
  int s = readStatus(statusFd);
  statusFd = -1;
  return s;
}
HostPipe::~HostPipe() {
  if (fd >= 0) close(fd);
  if (statusFd >= 0) close(statusFd);
}

// --- the namespace ---
void setMaps(int uid, int gid, int inUid, int inGid) {
  writeFile("/proc/self/setgroups", "deny");
  writeFile("/proc/self/uid_map", std::to_string(inUid) + " " + std::to_string(uid) + " 1");
  writeFile("/proc/self/gid_map", std::to_string(inGid) + " " + std::to_string(gid) + " 1");
}
static void mnt(const char *src, const Str &dst, const char *type, unsigned long fl, const char *data = nullptr) {
  if (mount(src, dst.c_str(), type, fl, data) < 0) sysErr("mounting '" + Str(src ? src : "") + "' on '" + dst + "'");
}

// a new root: a tmpfs that holds the host's top-level directories (bound with their submounts) and the private store at /nix
static void buildRoot(const Str &root, const Str &mp) {
  mnt("none", "/", nullptr, MS_REC | MS_PRIVATE);
  mnt("nfcnix", mp, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755,size=1m");
  if (mount(nullptr, mp.c_str(), nullptr, MS_UNBINDABLE, nullptr) < 0) sysErr("mount");
  for (auto &n : listDir("/")) {
    if (n == "nix") continue;
    Str src = "/" + n, dst = mp + "/" + n;
    struct stat st;
    if (lstat(src.c_str(), &st) < 0) continue;
    if (S_ISLNK(st.st_mode)) {
      if (symlink(readLink(src).c_str(), dst.c_str()) < 0) sysErr("creating '" + dst + "'");
      continue;
    }
    if (S_ISDIR(st.st_mode)) mkdir(dst.c_str(), 0755);
    else if (S_ISREG(st.st_mode)) close(open(dst.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0644));
    else continue;
    // an entry that cannot be bound (a directory without access) is left as an empty one
    if (mount(src.c_str(), dst.c_str(), nullptr, MS_BIND | MS_REC, nullptr) < 0 && errno != EACCES && errno != EPERM)
      sysErr("binding '" + src + "'");
  }
  Str nix = mp + "/nix";
  mkdir(nix.c_str(), 0755);
  mnt((root + "/nix").c_str(), nix, nullptr, MS_BIND | MS_REC);
  if (hostHasStore) {   // execInStore puts the host's store under ours, for host programs that a shell still has on its PATH
    mkdir((mp + "/.host-nix").c_str(), 0755);
    mnt("/nix", mp + "/.host-nix", nullptr, MS_BIND | MS_REC);
  }
  char cwd[PATH_MAX];
  bool haveCwd = getcwd(cwd, sizeof cwd);
  if (chdir(mp.c_str()) < 0) sysErr("chdir");
  // pivot_root(".", "."): the old root ends up stacked on the new one and is detached
  if (syscall(SYS_pivot_root, ".", ".") < 0) sysErr("pivot_root");
  if (umount2(".", MNT_DETACH) < 0) sysErr("detaching the old root");
  if (chdir("/") < 0 || (haveCwd && chdir(cwd) < 0)) {}
}

void enterNamespace(int, char **) {
  struct stat a, b;
  // inside a shell that nfcnix started, /nix is already the private store; the new namespace is built the same way
  hostHasStore = isDir("/nix/store") && !listDir("/nix/store").empty() &&
                 !(stat("/nix/store", &a) == 0 && stat((storeRoot + "/nix/store").c_str(), &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino);
  mkdirs(storeRoot + "/nix/store");
  mkdirs(storeRoot + "/nix/var/nix/tmp");
  Str mp = storeRoot + "/nix/var/nix/mnt";
  mkdirs(mp);
  int sv[2];
  if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) sysErr("socketpair");
  int big = 1 << 20;
  for (int s : sv) setsockopt(s, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
  pid_t child = fork();
  if (child < 0) sysErr("fork");
  if (child) {
    close(sv[1]);
    // the profile's commands come last here: they start this tool again, which should work with the host's git
    Str bin = storeRoot + "/bin", path = getEnv("PATH");
    Strs l = splitStr(path, ':');
    if (std::erase(l, bin)) l.push_back(bin), setenv("PATH", joinStr(":", l).c_str(), 1);
    agentLoop(sv[0], child);
  }
  close(sv[0]);
  agentSock = sv[1];
  prctl(PR_SET_PDEATHSIG, SIGTERM);
  int uid = (int)getuid(), gid = (int)getgid();
  // root that may mount needs no user namespace, and keeps every user id
  if (!(uid == 0 && unshare(CLONE_NEWNS) == 0)) {
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS) < 0)
      throw Error(Str("cannot create a user namespace (") + strerror(errno) +
                  "): this system does not allow unprivileged user namespaces. See kernel.unprivileged_userns_clone, "
                  "user.max_user_namespaces and kernel.apparmor_restrict_unprivileged_userns, or a container's seccomp profile");
    setMaps(uid, gid, uid, gid);
  }
  buildRoot(storeRoot, mp);
}

static void overlayHostStore() {
  if (hostHasStore) {
    Str opt = "lowerdir=/nix/store:/.host-nix/store";
    if (mount("overlay", "/nix/store", "overlay", MS_RDONLY, opt.c_str()) < 0)
      warnMsg(Str("the host's own /nix/store is hidden in this environment (overlay mount: ") + strerror(errno) + ")");
  }
}
// for a child of this process: its own mount namespace, so that this one keeps writing to the store
void showHostStore() {
  if (hostHasStore && unshare(CLONE_NEWNS) == 0) overlayHostStore();
}

// /nix is again what the host has there, or nothing, for a program that makes a namespace of its own
void leaveStore() {
  const bool bad = hostHasStore ? mount("/.host-nix", "/nix", nullptr, MS_BIND | MS_REC, nullptr) : mount("tmpfs", "/nix", "tmpfs", MS_RDONLY, "size=4k");
  if (bad) sysErr("leaving the store of the evaluation");
  hostHasStore = false;   // nothing is to be shown beside it
}
Str startDir;
void execInStore(const Strs &argv, const StrMap &env) {
  helperEnd();
  overlayHostStore();
  if (!startDir.empty() && chdir(startDir.c_str()) < 0) sysErr("changing the directory to '" + startDir + "'");
  // a killed "nfcxx nix run" does not leave its program behind: the setting is the calling thread's, and outlives an exec
  prctl(PR_SET_PDEATHSIG, SIGTERM);
  signal(SIGPIPE, SIG_DFL);
  clearenv();
  for (auto &[k, v] : env) setenv(k.c_str(), v.c_str(), 1);
  std::vector<char *> a;
  Strs copy = argv;
  for (auto &x : copy) a.push_back(x.data());
  a.push_back(nullptr);
  execvp(a[0], a.data());
  throw Error("unable to execute '" + argv[0] + "': " + strerror(errno));
}
