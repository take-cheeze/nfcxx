// nfcast-cmake: execute_process as an entry of the dependency window (nfcast_cmake_graph.cpp). Its processes start when
// what they read and write is final and run while the task goes on; the scheduler polls their pipes and children between
// turns, and the entry commits (result variables, uncaptured output, COMMAND_ERROR_IS_FATAL) in program order.
//
// What a process touches is inferred from its arguments: the paths among them (an argument, or a word of one, that is
// absolute, contains a '/', names something that exists, or looks like a file name: name.ext; also the value of
// --opt=path and -Ipath), INPUT_FILE (read), OUTPUT_FILE and ERROR_FILE (written). A path is taken as read and written,
// except under the system directories (read). Two processes whose paths do not overlap run at the same time.
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "nfcast_cmake_impl.hpp"

#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#define NFCAST_CMAKE_PROC 1
#endif

namespace nfcast {
namespace cmake {

struct Proc {
  std::vector<int> pids;            // pid_t; 0 once reaped
  std::vector<std::string> status;  // per command: exit code or what ended it
  std::string exec_error;           // a command that could not start
  int out_fd = -1, err_fd = -1;
  std::string out, err;
  bool pass_out = false, pass_err = false;  // the stream is not captured by an option: printed at the commit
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
Entry::Entry() = default;
Entry::~Entry() = default;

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

const char* const kKeywords[] = {"COMMAND", "WORKING_DIRECTORY", "TIMEOUT", "RESULT_VARIABLE", "RESULTS_VARIABLE",
                                 "OUTPUT_VARIABLE", "ERROR_VARIABLE", "INPUT_FILE", "OUTPUT_FILE", "ERROR_FILE",
                                 "OUTPUT_QUIET", "ERROR_QUIET", "OUTPUT_STRIP_TRAILING_WHITESPACE",
                                 "ERROR_STRIP_TRAILING_WHITESPACE", "ENCODING", "ECHO_OUTPUT_VARIABLE",
                                 "ECHO_ERROR_VARIABLE", "COMMAND_ECHO", "COMMAND_ERROR_IS_FATAL"};

bool keyword(const std::string& s) {
  for (const char* k : kKeywords)
    if (s == k) return true;
  return false;
}

// execute_process's arguments. An unknown argument (nullopt) can only be a value here; the caller refuses splices.
struct Spec {
  std::vector<std::vector<std::optional<std::string>>> cmds;
  std::optional<std::string> wd, input_file, output_file, error_file;
  bool has_wd = false, has_in = false, has_out_file = false, has_err_file = false;
  bool out_quiet = false, err_quiet = false;
  std::optional<std::string> timeout;
  std::optional<std::string> result_var, results_var, output_var, error_var, fatal;
  bool has_result = false, has_results = false, has_output = false, has_error = false;
  bool strip_out = false, strip_err = false;
};

bool parse_spec(const std::vector<ProcArg>& a, Spec& s, std::string& err) {
  for (std::size_t k = 0; k < a.size(); ++k) {
    if (!a[k].v) {
      err = " given an argument that is not known yet.";
      return false;
    }
    const std::string& w = *a[k].v;
    auto value = [&](bool& has) -> std::optional<std::string> {
      has = true;
      if (k + 1 >= a.size()) {
        err = " given " + w + " with no value.";
        return std::nullopt;
      }
      return a[++k].v;
    };
    bool dummy = false;
    if (w == "COMMAND") {
      s.cmds.emplace_back();
      while (k + 1 < a.size() && !(a[k + 1].v && keyword(*a[k + 1].v))) s.cmds.back().push_back(a[++k].v);
    } else if (w == "WORKING_DIRECTORY") s.wd = value(s.has_wd);
    else if (w == "TIMEOUT") s.timeout = value(dummy);
    else if (w == "RESULT_VARIABLE") s.result_var = value(s.has_result);
    else if (w == "RESULTS_VARIABLE") s.results_var = value(s.has_results);
    else if (w == "OUTPUT_VARIABLE") s.output_var = value(s.has_output);
    else if (w == "ERROR_VARIABLE") s.error_var = value(s.has_error);
    else if (w == "INPUT_FILE") s.input_file = value(s.has_in);
    else if (w == "OUTPUT_FILE") s.output_file = value(s.has_out_file);
    else if (w == "ERROR_FILE") s.error_file = value(s.has_err_file);
    else if (w == "OUTPUT_QUIET") s.out_quiet = true;
    else if (w == "ERROR_QUIET") s.err_quiet = true;
    else if (w == "OUTPUT_STRIP_TRAILING_WHITESPACE") s.strip_out = true;
    else if (w == "ERROR_STRIP_TRAILING_WHITESPACE") s.strip_err = true;
    else if (w == "ENCODING" || w == "COMMAND_ECHO") value(dummy);
    else if (w == "ECHO_OUTPUT_VARIABLE" || w == "ECHO_ERROR_VARIABLE") {
    } else if (w == "COMMAND_ERROR_IS_FATAL") {
      bool h = false;
      s.fatal = value(h);
      if (!s.fatal) s.fatal = std::string("?");
    } else {
      err = " given unknown argument \"" + w + "\".";
      return false;
    }
    if (!err.empty()) return false;
  }
  if (s.cmds.empty()) {
    err = " called with no COMMAND argument.";
    return false;
  }
  for (auto& c : s.cmds)
    if (c.empty()) {
      err = " given COMMAND argument with no value.";
      return false;
    }
  return true;
}

std::string cwd_now() {
#ifdef NFCAST_CMAKE_PROC
  char buf[4096];
  if (getcwd(buf, sizeof buf)) return buf;
#endif
  return ".";
}

bool exists(const std::string& p) {
#ifdef NFCAST_CMAKE_PROC
  struct stat st;
  return stat(p.c_str(), &st) == 0;
#else
  (void)p;
  return false;
#endif
}

bool system_path(const std::string& p) {
  for (const char* d : {"/usr/", "/bin/", "/sbin/", "/lib", "/etc/", "/opt/", "/proc/", "/dev/", "/sys/", "/System/", "/Library/"})
    if (p.compare(0, std::strlen(d), d) == 0) return true;
  return false;
}

bool looks_like_file(const std::string& w) {
  std::size_t dot = w.rfind('.');
  if (dot == std::string::npos || dot == 0 || dot + 1 >= w.size() || w.size() - dot - 1 > 10) return false;
  bool digits_only = true;
  for (char c : w) {
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-' || c == '+')) return false;
    if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') digits_only = false;
  }
  for (std::size_t i = dot + 1; i < w.size(); ++i)
    if (!std::isalnum(static_cast<unsigned char>(w[i]))) return false;
  return !digits_only;  // 3.28 is a version
}

// The paths in one argument of a command line (an argument with spaces is read as a shell command: its words).
void paths_in(Impl& I, const std::string& arg, const std::string& base, std::vector<std::string>& out) {
  std::vector<std::string> words;
  std::string cur;
  for (char c : arg) {
    if (std::isspace(static_cast<unsigned char>(c)) || std::strchr("<>|;&()'\"`", c)) {
      if (!cur.empty()) words.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  if (!cur.empty()) words.push_back(cur);
  for (std::string w : words) {
    if (w.find("://") != std::string::npos) continue;
    std::size_t eq = w.find('=');
    if (w[0] == '-') {
      if (eq != std::string::npos) w = w.substr(eq + 1);
      else if (w.size() > 2 && w[1] != '-' && (w[2] == '/' || w[2] == '.')) w = w.substr(2);
      else continue;
    } else if (eq != std::string::npos && w.find('/', eq) != std::string::npos) {
      w = w.substr(eq + 1);
    }
    if (w.empty()) continue;
    std::string abs = I.abs_path(base, w);
    if (w[0] == '/' || w.find('/') != std::string::npos || looks_like_file(w) || exists(abs)) out.push_back(abs);
  }
}

}  // namespace

Effects process_effects(Impl& I, const std::vector<ProcArg>& args, const std::string& base) {
  Effects e;
  e.kind = Effects::Process;
  bool splice = false;
  for (const ProcArg& p : args) splice = splice || p.splice;
  Spec s;
  std::string err;
  // a placeholder for the unknown values, so the keywords are found: an unknown command argument is any file
  std::vector<ProcArg> a = args;
  bool unknown_cmd = false;
  {
    bool in_cmd = false;
    for (ProcArg& p : a) {
      if (p.v) {
        if (*p.v == "COMMAND") in_cmd = true;
        else if (keyword(*p.v)) in_cmd = false;
      } else if (in_cmd) {
        unknown_cmd = true;
        p.v = std::string("\x01");
      }
    }
  }
  if (splice || !parse_spec(a, s, err)) {
    // its effects are not known: any file, any variable (refined when it starts)
    e.approx = true;
    e.run_reads = {Res{Res::File, std::string()}, Res{Res::Env, std::string()}};
    e.run_writes = {Res{Res::File, std::string()}};
    e.reads = e.run_reads;
    e.writes = e.run_writes;
    e.writes.push_back(Res{Res::Var, std::string()});
    e.writes.push_back(Res{Res::Out, std::string()});
    e.reads.push_back(Res{Res::Ctl, std::string()});
    e.writes.push_back(Res{Res::Ctl, std::string()});
    e.may_fail = true;
    return e;
  }
  std::string bin = base;
  std::string wd = !s.has_wd ? cwd_now() : s.wd ? I.abs_path(bin, *s.wd) : std::string();
  auto rf = [&](const std::string& p) { e.run_reads.push_back(Res{Res::File, p}); };
  auto wf = [&](const std::string& p) { e.run_writes.push_back(Res{Res::File, p}); };
  e.run_reads.push_back(Res{Res::Env, std::string()});
  if (unknown_cmd || wd.empty()) {
    rf(std::string());
    wf(std::string());
  }
  for (auto& cmd : s.cmds) {
    for (std::size_t i = 0; i < cmd.size(); ++i) {
      if (!cmd[i] || *cmd[i] == "\x01") continue;
      std::vector<std::string> ps;
      if (i == 0) {  // the program: read, when it is a path
        if (cmd[i]->find('/') != std::string::npos) rf(I.abs_path(wd, *cmd[i]));
        continue;
      }
      paths_in(I, *cmd[i], wd.empty() ? bin : wd, ps);
      for (const std::string& p : ps) {
        rf(p);
        if (!system_path(p)) wf(p);
      }
    }
  }
  const std::string& files_in = wd.empty() ? bin : wd;  // a relative file name is in the working directory
  if (s.has_in) s.input_file ? rf(I.abs_path(files_in, *s.input_file)) : rf(std::string());
  if (s.has_out_file) s.output_file ? wf(I.abs_path(files_in, *s.output_file)) : wf(std::string());
  if (s.has_err_file) s.error_file ? wf(I.abs_path(files_in, *s.error_file)) : wf(std::string());
  e.reads = e.run_reads;
  e.writes = e.run_writes;
  auto wv = [&](bool has, const std::optional<std::string>& v) {
    if (has) e.writes.push_back(Res{Res::Var, v ? *v : std::string()});
  };
  wv(s.has_result, s.result_var);
  wv(s.has_results, s.results_var);
  wv(s.has_output, s.output_var);
  wv(s.has_error, s.error_var);
  bool pass = (!s.has_output && !s.has_out_file && !s.out_quiet) || (!s.has_error && !s.has_err_file && !s.err_quiet);
  if (pass) {
    e.reads.push_back(Res{Res::Ctl, std::string()});
    e.writes.push_back(Res{Res::Out, std::string()});
  }
  if (s.fatal) {
    e.may_fail = true;
    e.reads.push_back(Res{Res::Ctl, std::string()});
    e.writes.push_back(Res{Res::Ctl, std::string()});
    e.writes.push_back(Res{Res::Out, std::string()});
  }
  return e;
}

bool Impl::start_process(Entry& e, const std::vector<std::string>& a, std::string& err) {
#ifndef NFCAST_CMAKE_PROC
  (void)e;
  (void)a;
  err = "execute_process is not supported on this platform";
  return false;
#else
  std::vector<ProcArg> pa;
  for (const std::string& x : a) {
    ProcArg p;
    p.v = x;
    pa.push_back(std::move(p));
  }
  Spec s;
  if (!parse_spec(pa, s, err)) return false;
  auto p = std::make_unique<Proc>();
  p->result_var = s.result_var.value_or("");
  p->results_var = s.results_var.value_or("");
  p->output_var = s.output_var.value_or("");
  p->error_var = s.error_var.value_or("");
  p->strip_out = s.strip_out;
  p->strip_err = s.strip_err;
  p->fatal = s.fatal.value_or("");
  std::string base = e.dir->binary;
  std::string wd = s.wd ? *s.wd : std::string();
  if (!wd.empty()) wd = abs_path(base, wd);
  if (!wd.empty()) base = wd;  // as cmake, relative INPUT_, OUTPUT_ and ERROR_FILE are in the working directory
  std::string input_file = s.input_file.value_or(""), output_file = s.output_file.value_or(""), error_file = s.error_file.value_or("");
  int out_pipe[2] = {-1, -1}, err_pipe[2] = {-1, -1};
  int in_fd = -1, out_file_fd = -1, err_file_fd = -1;
  int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
  bool merged = !p->output_var.empty() && p->output_var == p->error_var;
  p->pass_out = p->output_var.empty() && output_file.empty() && !s.out_quiet;
  p->pass_err = p->error_var.empty() && error_file.empty() && !s.err_quiet;
  if ((!p->output_var.empty() || p->pass_out) && pipe(out_pipe) != 0) {
    err = std::string(" could not create a pipe: ") + std::strerror(errno);
    return false;
  }
  if ((!p->error_var.empty() || p->pass_err) && !merged && pipe(err_pipe) != 0) {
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
  int stdout_fd = out_pipe[1] >= 0 ? out_pipe[1] : out_file_fd >= 0 ? out_file_fd : devnull;
  int stderr_fd = merged ? out_pipe[1] : err_pipe[1] >= 0 ? err_pipe[1] : err_file_fd >= 0 ? err_file_fd : devnull;
  int prev_read = in_fd;
  std::vector<std::vector<std::string>> cmds;
  for (auto& c : s.cmds) {
    cmds.emplace_back();
    for (auto& w : c) cmds.back().push_back(w.value_or(""));
  }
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
    for (auto& x : cmds[i]) argv.push_back(const_cast<char*>(x.c_str()));
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid == 0) {
      int child_in = prev_read;
      int child_out = last ? stdout_fd : link[1];
      if (child_in >= 0 && child_in != 0) dup2(child_in, 0);
      if (child_out != 1) dup2(child_out, 1);
      if (stderr_fd != 2) dup2(stderr_fd, 2);
      if (!wd.empty() && chdir(wd.c_str()) != 0) {
        int er = errno;
        ssize_t w = ::write(report[1], &er, sizeof er);
        (void)w;
        _exit(127);
      }
      execvp(argv[0], argv.data());
      int er = errno;
      ssize_t w = ::write(report[1], &er, sizeof er);
      (void)w;
      _exit(127);
    }
    close(report[1]);
    int er = 0;
    ssize_t got = pid > 0 ? read(report[0], &er, sizeof er) : 0;
    close(report[0]);
    if (pid < 0) {
      p->status[i] = std::strerror(errno);
      if (p->exec_error.empty()) p->exec_error = p->status[i];
    } else if (got == static_cast<ssize_t>(sizeof er)) {
      int st;
      waitpid(pid, &st, 0);
      p->status[i] = std::strerror(er);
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
  if (s.timeout) {
    double timeout = std::atof(s.timeout->c_str());
    if (timeout >= 0) p->deadline_ms = now_ms() + static_cast<long long>(timeout * 1000);
  }
  e.proc = std::move(p);
  procs.push_back(&e);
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
  for (Entry* e : procs) {
    Proc* p = e->proc.get();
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
  now = now_ms();
  std::vector<Entry*> done;
  for (Entry* e : procs) {
    Proc* p = e->proc.get();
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
    if (all && p->out_fd < 0 && p->err_fd < 0) done.push_back(e);
  }
  std::vector<TaskId> moved;
  for (Entry* e : done) {
    procs.erase(std::remove(procs.begin(), procs.end(), e), procs.end());
    e->st = Entry::Ran;
    if (e->task && std::find(moved.begin(), moved.end(), e->task) == moved.end()) moved.push_back(e->task);
  }
  for (TaskId id : moved) {
    auto it = tasks.find(id);
    if (it != tasks.end() && it->second->st != Task::Done && it->second->st != Task::Failed) advance(*it->second);
  }
  return !done.empty();
#endif
}

void Impl::stop_process(Entry& e) {
  if (!e.proc) return;
  procs.erase(std::remove(procs.begin(), procs.end(), &e), procs.end());
  e.proc.reset();
}

void Impl::commit_process(Task& t, Entry& e) {
  std::unique_ptr<Proc> p = std::move(e.proc);
  if (!p) return;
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
  auto pass = [&](int stream, const std::string& data) {
    if (data.empty()) return;
    if (st->on_output) {
      st->on_output(stream, data);
      return;
    }
#ifdef NFCAST_CMAKE_PROC
    if (stream == 1) std::fflush(stdout);
    std::size_t off = 0;
    while (off < data.size()) {
      ssize_t w = ::write(stream, data.data() + off, data.size() - off);
      if (w <= 0) break;
      off += static_cast<std::size_t>(w);
    }
#endif
  };
  if (p->pass_out) pass(1, p->out);
  if (p->pass_err) pass(2, p->err);
  if (!p->fatal.empty()) {
    std::string failed;
    for (std::size_t k = 0; k < p->status.size(); ++k) {
      if (p->fatal == "LAST" && k + 1 != p->status.size()) continue;
      if (p->status[k] != "0")
        failed += "\n  " + std::to_string(k + 1) + ": \"" +
                  (std::all_of(p->status[k].begin(), p->status[k].end(), ::isdigit) ? "Child return code: " + p->status[k] : p->status[k]) + "\"";
    }
    if (!failed.empty()) throw CmdError{"execute_process failed command indexes:" + failed};
  }
}

namespace {
// Called directly only through cmake_language(CALL execute_process ...) (a barrier: nothing else is pending): it waits.
void b_execute_process(Impl& I, Task& t, const Cmd&, std::vector<std::string>& a) {
  Entry e;
  e.dir = I.dir_of(t);
  std::string err;
  if (!I.start_process(e, a, err)) throw CmdError{"execute_process" + err};
  while (e.st != Entry::Ran) I.poll_processes(50);
  I.commit_process(t, e);
}
}  // namespace

void register_process_builtins(Impl& I) { I.builtins["execute_process"] = b_execute_process; }

}  // namespace cmake
}  // namespace nfcast
