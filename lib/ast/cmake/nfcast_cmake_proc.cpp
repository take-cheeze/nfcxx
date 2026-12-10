// nfcast-cmake: execute_process without blocking the other tasks. The calling task waits (Task::WaitProc) while its
// pipeline runs; the scheduler polls the pipes and the children of every waiting task between turns.
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

#include "nfcast_cmake_impl.hpp"

#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#define NFCAST_CMAKE_PROC 1
#endif

namespace nfcast {
namespace cmake {

struct Proc {
  std::vector<int> pids;  // pid_t; 0 once reaped
  std::vector<std::string> status;  // per command: exit code or what ended it
  std::string exec_error;           // a command that could not start
  int out_fd = -1, err_fd = -1;
  std::string out, err;
  std::string result_var, results_var, output_var, error_var;
  bool strip_out = false, strip_err = false;
  std::string fatal;  // COMMAND_ERROR_IS_FATAL: ANY or LAST
  long long deadline_ms = 0;
  bool timed_out = false;
  ~Proc() {
#ifdef NFCAST_CMAKE_PROC
    for (int& p : pids)
      if (p > 0) {
        kill(p, SIGKILL);
        int st;
        waitpid(p, &st, 0);
        p = 0;
      }
    if (out_fd >= 0) close(out_fd);
    if (err_fd >= 0) close(err_fd);
#endif
  }
};

Task::Task() = default;
Task::~Task() = default;

namespace {

long long now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string rstrip(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\n' || s.back() == '\r' || s.back() == '\t' || s.back() == '\f' ||
                        s.back() == '\v'))
    s.pop_back();
  return s;
}

}  // namespace

bool Impl::start_process(Task& t, std::vector<std::string>& a, std::string& err) {
#ifndef NFCAST_CMAKE_PROC
  (void)t;
  (void)a;
  err = "execute_process is not supported on this platform";
  return false;
#else
  std::vector<std::vector<std::string>> cmds;
  std::string wd, input_file, output_file, error_file;
  bool out_quiet = false, err_quiet = false;
  double timeout = -1;
  auto p = std::make_unique<Proc>();
  for (std::size_t k = 0; k < a.size(); ++k) {
    const std::string& s = a[k];
    auto value = [&]() -> std::string {
      if (k + 1 >= a.size()) {
        err = " given " + s + " with no value.";
        return std::string();
      }
      return a[++k];
    };
    if (s == "COMMAND") {
      cmds.emplace_back();
      while (k + 1 < a.size()) {
        const std::string& n = a[k + 1];
        static const char* kws[] = {"COMMAND", "WORKING_DIRECTORY", "TIMEOUT", "RESULT_VARIABLE", "RESULTS_VARIABLE",
                                    "OUTPUT_VARIABLE", "ERROR_VARIABLE", "INPUT_FILE", "OUTPUT_FILE", "ERROR_FILE",
                                    "OUTPUT_QUIET", "ERROR_QUIET", "OUTPUT_STRIP_TRAILING_WHITESPACE",
                                    "ERROR_STRIP_TRAILING_WHITESPACE", "ENCODING", "ECHO_OUTPUT_VARIABLE",
                                    "ECHO_ERROR_VARIABLE", "COMMAND_ECHO", "COMMAND_ERROR_IS_FATAL"};
        bool kw = false;
        for (const char* x : kws)
          if (n == x) kw = true;
        if (kw) break;
        cmds.back().push_back(n);
        ++k;
      }
    } else if (s == "WORKING_DIRECTORY") wd = value();
    else if (s == "TIMEOUT") timeout = std::atof(value().c_str());
    else if (s == "RESULT_VARIABLE") p->result_var = value();
    else if (s == "RESULTS_VARIABLE") p->results_var = value();
    else if (s == "OUTPUT_VARIABLE") p->output_var = value();
    else if (s == "ERROR_VARIABLE") p->error_var = value();
    else if (s == "INPUT_FILE") input_file = value();
    else if (s == "OUTPUT_FILE") output_file = value();
    else if (s == "ERROR_FILE") error_file = value();
    else if (s == "OUTPUT_QUIET") out_quiet = true;
    else if (s == "ERROR_QUIET") err_quiet = true;
    else if (s == "OUTPUT_STRIP_TRAILING_WHITESPACE") p->strip_out = true;
    else if (s == "ERROR_STRIP_TRAILING_WHITESPACE") p->strip_err = true;
    else if (s == "ENCODING" || s == "COMMAND_ECHO") value();
    else if (s == "ECHO_OUTPUT_VARIABLE" || s == "ECHO_ERROR_VARIABLE") {
    } else if (s == "COMMAND_ERROR_IS_FATAL") p->fatal = value();
    else {
      err = " given unknown argument \"" + s + "\".";
      return false;
    }
    if (!err.empty()) return false;
  }
  if (cmds.empty()) {
    err = " called with no COMMAND argument.";
    return false;
  }
  for (auto& c : cmds)
    if (c.empty()) {
      err = " given COMMAND argument with no value.";
      return false;
    }
  std::string base = dir_of(t)->binary;
  if (!wd.empty()) wd = abs_path(base, wd);
  int out_pipe[2] = {-1, -1}, err_pipe[2] = {-1, -1};
  int in_fd = -1, out_file_fd = -1, err_file_fd = -1;
  int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
  bool merged = !p->output_var.empty() && p->output_var == p->error_var;
  if (!p->output_var.empty() && pipe(out_pipe) != 0) {
    err = std::string(" could not create a pipe: ") + std::strerror(errno);
    return false;
  }
  if (!p->error_var.empty() && !merged && pipe(err_pipe) != 0) {
    err = std::string(" could not create a pipe: ") + std::strerror(errno);
    return false;
  }
  if (!input_file.empty()) in_fd = open(abs_path(base, input_file).c_str(), O_RDONLY | O_CLOEXEC);
  if (!output_file.empty())
    out_file_fd = open(abs_path(base, output_file).c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
  if (!error_file.empty()) {
    if (error_file == output_file) err_file_fd = out_file_fd;
    else err_file_fd = open(abs_path(base, error_file).c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
  }
  for (int fd : {out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]})
    if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
  int stdout_fd = out_pipe[1] >= 0 ? out_pipe[1] : out_file_fd >= 0 ? out_file_fd : out_quiet ? devnull : 1;
  int stderr_fd = merged ? out_pipe[1] : err_pipe[1] >= 0 ? err_pipe[1] : err_file_fd >= 0 ? err_file_fd : err_quiet ? devnull : 2;
  int prev_read = in_fd;
  p->status.assign(cmds.size(), std::string());
  for (std::size_t i = 0; i < cmds.size(); ++i) {
    int link[2] = {-1, -1};
    bool last = i + 1 == cmds.size();
    if (!last && pipe(link) != 0) break;
    if (link[0] >= 0) fcntl(link[0], F_SETFD, FD_CLOEXEC);
    if (link[1] >= 0) fcntl(link[1], F_SETFD, FD_CLOEXEC);
    int report[2];
    if (pipe(report) != 0) break;
    fcntl(report[0], F_SETFD, FD_CLOEXEC);
    fcntl(report[1], F_SETFD, FD_CLOEXEC);
    std::vector<char*> argv;
    for (auto& s : cmds[i]) argv.push_back(const_cast<char*>(s.c_str()));
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid == 0) {
      int child_in = prev_read;
      int child_out = last ? stdout_fd : link[1];
      if (child_in >= 0 && child_in != 0) dup2(child_in, 0);
      if (child_out != 1) dup2(child_out, 1);
      if (stderr_fd != 2) dup2(stderr_fd, 2);
      if (!wd.empty() && chdir(wd.c_str()) != 0) {
        int e = errno;
        ssize_t w = ::write(report[1], &e, sizeof e);
        (void)w;
        _exit(127);
      }
      execvp(argv[0], argv.data());
      int e = errno;
      ssize_t w = ::write(report[1], &e, sizeof e);
      (void)w;
      _exit(127);
    }
    close(report[1]);
    int e = 0;
    ssize_t got = pid > 0 ? read(report[0], &e, sizeof e) : 0;
    close(report[0]);
    if (pid < 0) {
      p->status[i] = std::strerror(errno);
      if (p->exec_error.empty()) p->exec_error = p->status[i];
    } else if (got == static_cast<ssize_t>(sizeof e)) {
      int st;
      waitpid(pid, &st, 0);
      p->status[i] = std::strerror(e);
      if (p->exec_error.empty()) p->exec_error = p->status[i];
      p->pids.push_back(0);
    } else {
      p->pids.push_back(pid);
    }
    if (prev_read >= 0) close(prev_read);
    if (link[1] >= 0) close(link[1]);
    prev_read = link[0];
  }
  if (prev_read >= 0) close(prev_read);
  if (out_pipe[1] >= 0) close(out_pipe[1]);
  if (err_pipe[1] >= 0) close(err_pipe[1]);
  if (out_file_fd >= 0) close(out_file_fd);
  if (err_file_fd >= 0 && err_file_fd != out_file_fd) close(err_file_fd);
  if (devnull >= 0) close(devnull);
  p->out_fd = out_pipe[0];
  p->err_fd = err_pipe[0];
  for (int fd : {p->out_fd, p->err_fd})
    if (fd >= 0) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  if (timeout >= 0) p->deadline_ms = now_ms() + static_cast<long long>(timeout * 1000);
  t.proc = std::move(p);
  t.st = Task::WaitProc;
  procs.push_back(&t);
  return true;
#endif
}

bool Impl::poll_processes(int timeout_ms) {
#ifndef NFCAST_CMAKE_PROC
  (void)timeout_ms;
  return false;
#else
  std::vector<pollfd> fds;
  std::vector<std::pair<Proc*, bool>> owners;  // (proc, is stdout)
  bool unpolled = false;
  long long now = now_ms();
  for (Task* t : procs) {
    Proc* p = t->proc.get();
    if (p->out_fd >= 0) {
      fds.push_back(pollfd{p->out_fd, POLLIN, 0});
      owners.emplace_back(p, true);
    }
    if (p->err_fd >= 0) {
      fds.push_back(pollfd{p->err_fd, POLLIN, 0});
      owners.emplace_back(p, false);
    }
    if (p->out_fd < 0 && p->err_fd < 0) unpolled = true;
    if (p->deadline_ms) {
      long long left = p->deadline_ms - now;
      if (left < 0) left = 0;
      if (timeout_ms < 0 || left < timeout_ms) timeout_ms = static_cast<int>(left);
    }
  }
  if (unpolled && (timeout_ms < 0 || timeout_ms > 5)) timeout_ms = 5;
  int n = poll(fds.empty() ? nullptr : fds.data(), static_cast<nfds_t>(fds.size()), timeout_ms);
  if (n > 0) {
    char buf[65536];
    for (std::size_t k = 0; k < fds.size(); ++k) {
      if (!fds[k].revents) continue;
      Proc* p = owners[k].first;
      int& fd = owners[k].second ? p->out_fd : p->err_fd;
      std::string& dst = owners[k].second ? p->out : p->err;
      for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r > 0) {
          dst.append(buf, static_cast<std::size_t>(r));
          continue;
        }
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) break;
        close(fd);
        fd = -1;
        break;
      }
    }
  }
  bool ended = false;
  now = now_ms();
  std::vector<Task*> done;
  for (Task* t : procs) {
    Proc* p = t->proc.get();
    if (p->deadline_ms && now >= p->deadline_ms && !p->timed_out) {
      p->timed_out = true;
      for (int pid : p->pids)
        if (pid > 0) kill(pid, SIGKILL);
    }
    bool all = true;
    for (std::size_t i = 0; i < p->pids.size(); ++i) {
      int& pid = p->pids[i];
      if (pid <= 0) continue;
      int st;
      pid_t r = waitpid(pid, &st, WNOHANG);
      if (r == pid) {
        if (WIFEXITED(st)) p->status[i] = std::to_string(WEXITSTATUS(st));
        else if (WIFSIGNALED(st)) p->status[i] = p->timed_out ? "Process terminated due to timeout" : strsignal(WTERMSIG(st));
        pid = 0;
      } else {
        all = false;
      }
    }
    if (all && p->out_fd < 0 && p->err_fd < 0) done.push_back(t);
  }
  for (Task* t : done) {
    procs.erase(std::remove(procs.begin(), procs.end(), t), procs.end());
    finish_process(*t);
    ended = true;
  }
  return ended;
#endif
}

void Impl::stop_process(Task& t) {
  if (!t.proc) return;
  procs.erase(std::remove(procs.begin(), procs.end(), &t), procs.end());
  t.proc.reset();
}

void Impl::finish_process(Task& t) {
  std::unique_ptr<Proc> p = std::move(t.proc);
  t.st = Task::Ready;
  try {
    std::string last = p->status.empty() ? std::string() : p->status.back();
    if (p->timed_out) last = "Process terminated due to timeout";
    if (!p->result_var.empty()) set_var(t, p->result_var, last);
    if (!p->results_var.empty()) {
      std::string all;
      for (std::size_t k = 0; k < p->status.size(); ++k) all += (k ? ";" : "") + p->status[k];
      set_var(t, p->results_var, all);
    }
    if (!p->output_var.empty()) set_var(t, p->output_var, p->strip_out ? rstrip(p->out) : p->out);
    if (!p->error_var.empty() && p->error_var != p->output_var) set_var(t, p->error_var, p->strip_err ? rstrip(p->err) : p->err);
    if (!p->fatal.empty()) {
      std::string failed;
      for (std::size_t k = 0; k < p->status.size(); ++k) {
        if (p->fatal == "LAST" && k + 1 != p->status.size()) continue;
        if (p->status[k] != "0")
          failed += "\n  " + std::to_string(k + 1) + ": \"" +
                    (std::all_of(p->status[k].begin(), p->status[k].end(), ::isdigit) ? "Child return code: " + p->status[k] : p->status[k]) + "\"";
      }
      if (!failed.empty()) {
        fail(t, "execute_process failed command indexes:" + failed);
        return;
      }
    }
  } catch (const CmdError& e) {
    fail(t, e.msg);
    return;
  }
  ready.push_back(t.id);
}

namespace {
void b_execute_process(Impl& I, Task& t, const Cmd&, std::vector<std::string>& a) {
  std::string err;
  if (!I.start_process(t, a, err)) throw CmdError{"execute_process" + err};
}
}  // namespace

void register_process_builtins(Impl& I) { I.builtins["execute_process"] = b_execute_process; }

}  // namespace cmake
}  // namespace nfcast
