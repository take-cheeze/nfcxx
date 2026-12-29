// "nfcxx ctest" (build/nfctest, a link to build/nfcmake): runs the tests of a build directory. The CTestTestfile.cmake
// files that the generator writes (in CMake's format, so CMake's ctest reads them too) are run as scripts, with add_test,
// set_tests_properties and subdirs taken by this program. See docs/notes/nfcast-cmake.md, "The command line".
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "nfcast_cmake.hpp"
#include "presets.hpp"
#include "nfcast_cmake_regex.hpp"

namespace fs = std::filesystem;
using nfcast::cmake::Call;
using nfcast::cmake::Reply;
using nfcast::cmake::State;

namespace {

using Strings = std::vector<std::string>;
using Clock = std::chrono::steady_clock;

[[noreturn]] void fail(const std::string& why) {
  std::fprintf(stderr, "CMake Error: nfcast ctest: %s\n", why.c_str());
  std::exit(1);
}

bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

enum class Status { Pending, Running, Passed, Failed, Skipped, NotRun, Disabled };

struct Test {
  std::string name, dir;  // dir: the directory of the file that added it
  Strings command;
  std::map<std::string, std::string> props;
  int number = 0;  // 1-based, among all the tests
  bool selected = false;
  Status status = Status::Pending;
  std::string why;  // the status as the summary names it
  double seconds = 0;
  std::string output, reason;  // --output-junit: what it printed, and why it did not run

  Strings list(const char* key) const {
    auto it = props.find(key);
    return it == props.end() ? Strings() : State::split_list(it->second);
  }
  bool on(const char* key) const {
    auto it = props.find(key);
    return it != props.end() && State::is_true(it->second);
  }
  double number_of(const char* key, double otherwise) const {
    auto it = props.find(key);
    return it == props.end() ? otherwise : std::atof(it->second.c_str());
  }
};

struct Options {
  std::string dir, config;
  Strings include, exclude, include_labels, exclude_labels;
  bool show_only = false, verbose = false, quiet = false, output_on_failure = false, stop_on_failure = false, rerun_failed = false;
  int jobs = 1, repeat = 1;
  enum { Once, UntilFail, UntilPass, AfterTimeout } mode = Once;
  double timeout = 1500;  // DART_TESTING_TIMEOUT's default
  std::string no_tests;   // error, ignore
  std::string junit;      // --output-junit
};

// ---- reading the testfiles --------------------------------------------------------------------------------------------

struct Loader {
  std::vector<Test> tests;
  std::map<std::string, std::size_t> by_name;  // of the directory being read
  std::string dir;
  Strings subdirs;

  void read(const std::string& d, const std::string& config) {
    const std::string file = d + "/CTestTestfile.cmake";
    if (!fs::exists(file)) return;
    State S(d, d);
    S.sequential = true;
    S.set("CTEST_CONFIGURATION_TYPE", config);
    dir = d;
    by_name.clear();
    subdirs.clear();
    S.def_command("add_test", [this](Call& c) {
      const Strings& a = c.args();
      if (a.size() < 2) return Reply::error("add_test given too few arguments");
      Test t;
      t.name = a[0];
      t.dir = dir;
      t.command.assign(a.begin() + 1, a.end());
      auto had = by_name.find(t.name);
      if (had != by_name.end()) tests[had->second] = std::move(t);
      else {
        by_name[t.name] = tests.size();
        tests.push_back(std::move(t));
      }
      return Reply::ok();
    });
    S.def_command("set_tests_properties", [this](Call& c) {
      const Strings& a = c.args();
      auto p = std::find(a.begin(), a.end(), "PROPERTIES");
      if (p == a.end()) return Reply::error("set_tests_properties given no PROPERTIES");
      for (auto n = a.begin(); n != p; ++n) {
        auto it = by_name.find(*n);
        if (it == by_name.end()) continue;
        for (auto k = p + 1; k != a.end() && k + 1 != a.end(); k += 2) tests[it->second].props[*k] = *(k + 1);
      }
      return Reply::ok();
    });
    S.def_command("subdirs", [this](Call& c) {
      subdirs.insert(subdirs.end(), c.args().begin(), c.args().end());
      return Reply::ok();
    });
    auto r = S.exec("include([==[" + file + "]==])\n", "ctest");
    if (!r.ok()) fail("reading " + file + ": " + r.error);
    const Strings subs = subdirs;
    for (const std::string& s : subs) read(s[0] == '/' ? s : d + "/" + s, config);
  }
};

// ---- selecting --------------------------------------------------------------------------------------------------------

bool matches(const Strings& patterns, const std::string& text) {
  for (const std::string& p : patterns) {
    nfcast::cmake::Regex re;
    if (!re.compile(p)) fail("invalid regular expression \"" + p + "\"");
    if (re.search(text)) return true;
  }
  return false;
}

void select(std::vector<Test>& tests, const Options& o, const std::set<std::string>& last_failed) {
  auto labelled = [](const Test& t, const std::string& pattern) {
    for (const std::string& l : t.list("LABELS"))
      if (matches({pattern}, l)) return true;
    return false;
  };
  for (Test& t : tests) {
    t.selected = o.include.empty() || matches(o.include, t.name);
    for (const std::string& p : o.include_labels)  // every -L has to match some label
      if (!labelled(t, p)) t.selected = false;
    for (const std::string& p : o.exclude_labels)
      if (labelled(t, p)) t.selected = false;
    if (o.rerun_failed && !last_failed.count(std::to_string(t.number) + ":" + t.name)) t.selected = false;
  }
  // the setup and cleanup tests of the fixtures the selected tests need come with them
  for (bool more = true; more;) {
    more = false;
    std::set<std::string> needed;
    for (const Test& t : tests)
      if (t.selected)
        for (const std::string& f : t.list("FIXTURES_REQUIRED")) needed.insert(f);
    for (Test& t : tests) {
      if (t.selected) continue;
      for (const char* key : {"FIXTURES_SETUP", "FIXTURES_CLEANUP"})
        for (const std::string& f : t.list(key))
          if (needed.count(f) && !t.selected) t.selected = more = true;
    }
  }
}

// ---- running ----------------------------------------------------------------------------------------------------------

struct Running {
  Test* test = nullptr;
  pid_t pid = -1;
  int fd = -1;
  std::string output;
  Clock::time_point begin, end;
  bool timed_out = false;
};

void modify_environment(const Test& t) {
  for (const std::string& kv : t.list("ENVIRONMENT")) {
    const std::size_t eq = kv.find('=');
    if (eq == std::string::npos) unsetenv(kv.c_str());
    else setenv(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str(), 1);
  }
  std::map<std::string, std::string> before;
  for (const std::string& m : t.list("ENVIRONMENT_MODIFICATION")) {  // VAR=OP:VALUE
    const std::size_t eq = m.find('='), colon = m.find(':', eq == std::string::npos ? 0 : eq);
    if (eq == std::string::npos || colon == std::string::npos) continue;
    const std::string var = m.substr(0, eq), op = m.substr(eq + 1, colon - eq - 1), value = m.substr(colon + 1);
    const char* had = std::getenv(var.c_str());
    const std::string cur = had ? had : "";
    before.emplace(var, cur);
    auto join = [&](const std::string& a, const std::string& b, const char* sep) { return a.empty() ? b : b.empty() ? a : a + sep + b; };
    std::string next;
    if (op == "set") next = value;
    else if (op == "unset") {
      unsetenv(var.c_str());
      continue;
    } else if (op == "reset") next = before[var];
    else if (op == "string_append") next = cur + value;
    else if (op == "string_prepend") next = value + cur;
    else if (op == "path_list_append") next = join(cur, value, ":");
    else if (op == "path_list_prepend") next = join(value, cur, ":");
    else if (op == "cmake_list_append") next = join(cur, value, ";");
    else if (op == "cmake_list_prepend") next = join(value, cur, ";");
    else continue;
    setenv(var.c_str(), next.c_str(), 1);
  }
}

std::string working_directory(const Test& t) {
  auto it = t.props.find("WORKING_DIRECTORY");
  return it == t.props.end() || it->second.empty() ? t.dir : it->second;
}

// The program of the test: a path, or a file of the working directory, or one on PATH; empty when there is none.
std::string program_of(const Test& t) {
  const std::string& c = t.command[0];
  std::error_code ec;
  auto runs = [&](const std::string& p) { return fs::is_regular_file(p, ec) && access(p.c_str(), X_OK) == 0; };
  if (!c.empty() && c[0] == '/') return runs(c) ? c : "";
  const std::string local = working_directory(t) + "/" + c;
  if (runs(local)) return local;
  if (c.find('/') != std::string::npos) return "";
  const char* path = std::getenv("PATH");
  std::string p = path ? path : "";
  for (std::size_t from = 0; from <= p.size();) {
    std::size_t to = p.find(':', from);
    if (to == std::string::npos) to = p.size();
    const std::string candidate = p.substr(from, to - from) + "/" + c;
    if (runs(candidate)) return candidate;
    from = to + 1;
  }
  return "";
}

bool start(Running& r, const std::string& program) {
  int fds[2];
  if (pipe(fds) != 0) fail("pipe: " + std::string(std::strerror(errno)));
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  std::fflush(nullptr);
  r.begin = Clock::now();
  r.pid = fork();
  if (r.pid < 0) fail("fork: " + std::string(std::strerror(errno)));
  if (r.pid == 0) {
    setpgid(0, 0);
    dup2(fds[1], 1);
    dup2(fds[1], 2);
    close(fds[1]);
    if (chdir(working_directory(*r.test).c_str()) != 0) {
      std::fprintf(stderr, "Failed to change working directory to %s: %s\n", working_directory(*r.test).c_str(), std::strerror(errno));
      _exit(127);
    }
    modify_environment(*r.test);
    std::vector<char*> argv;
    for (const std::string& a : r.test->command) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    execv(program.c_str(), argv.data());
    std::fprintf(stderr, "%s: %s\n", program.c_str(), std::strerror(errno));
    _exit(127);
  }
  setpgid(r.pid, r.pid);
  close(fds[1]);
  r.fd = fds[0];
  fcntl(r.fd, F_SETFL, O_NONBLOCK);
  return true;
}

void drain(Running& r) {
  char buf[8192];
  for (;;) {
    const ssize_t n = r.fd < 0 ? 0 : read(r.fd, buf, sizeof buf);
    if (n > 0) r.output.append(buf, static_cast<std::size_t>(n));
    else if (n < 0 && errno == EINTR) continue;
    else {
      if (n == 0 && r.fd >= 0) close(r.fd), r.fd = -1;
      return;
    }
  }
}

// The status of an ended test, and for a failure what the progress line says.
std::string judge(Test& t, const Running& r, int status) {
  if (r.timed_out) {
    t.status = Status::Failed;
    t.why = "Timeout";
    return "***Timeout ";
  }
  if (WIFSIGNALED(status)) {
    const int sig = WTERMSIG(status);
    const char* name = sig == SIGSEGV ? "SegFault" : sig == SIGILL ? "Illegal" : sig == SIGINT ? "Interrupt" : sig == SIGFPE ? "Numerical"
                       : sig == SIGABRT ? "Child aborted" : "Other";
    t.status = Status::Failed;
    t.why = sig == SIGSEGV ? "SEGFAULT" : sig == SIGILL ? "ILLEGAL" : sig == SIGINT ? "INTERRUPT" : sig == SIGFPE ? "NUMERICAL"
            : sig == SIGABRT ? "Subprocess aborted" : "OTHER";
    return std::string("***Exception: ") + name;
  }
  const int code = WEXITSTATUS(status);
  auto skip = t.props.find("SKIP_RETURN_CODE");
  if ((skip != t.props.end() && code == std::atoi(skip->second.c_str())) || matches(t.list("SKIP_REGULAR_EXPRESSION"), r.output)) {
    t.status = Status::Skipped;
    t.why = "Skipped";
    t.reason = skip != t.props.end() && code == std::atoi(skip->second.c_str()) ? "SKIP_RETURN_CODE=" + skip->second
                                                                                : "SKIP_REGULAR_EXPRESSION_MATCHED";
    return "***Skipped ";
  }
  bool ok = code == 0;
  std::string note;
  const Strings pass = t.list("PASS_REGULAR_EXPRESSION"), bad = t.list("FAIL_REGULAR_EXPRESSION");
  auto all = [](const Strings& v) {
    std::string s = "[";
    for (const std::string& x : v) s += x + "\n";
    return s + "]";
  };
  if (!pass.empty()) {
    ok = matches(pass, r.output);
    if (!ok) note = "Required regular expression not found. Regex=" + all(pass);
  }
  if (matches(bad, r.output)) {
    ok = false;
    note = "Error regular expression found in output. Regex=" + all(bad);
  }
  if (t.on("WILL_FAIL")) ok = !ok;
  t.status = ok ? Status::Passed : Status::Failed;
  t.why = ok ? "Passed" : "Failed";
  return ok ? "   Passed  " : "***Failed  " + note;
}

struct Runner {
  std::vector<Test>& tests;
  const Options& o;
  std::ofstream log;
  int total = 0, started = 0, ended = 0;
  std::size_t width = 30;
  int digits = 1;  // of the largest selected test number
  bool stop = false;

  std::string index_text(const Test& t) const {
    const int w = digits;
    char buf[64];
    std::snprintf(buf, sizeof buf, "#%d:", t.number);
    std::string n = buf;
    n.insert(0, static_cast<std::size_t>(std::max(0, w + 2 - static_cast<int>(n.size()))), ' ');
    return n;
  }

  void line(const Test& t, const std::string& status, bool again = false) {
    if (!again) ++ended;
    const int w = static_cast<int>(std::to_string(total).size());
    char count[64], time[64];
    std::snprintf(count, sizeof count, "%*d/%d", w, ended, total);
    if (again) std::snprintf(count, sizeof count, "%*s", 2 * w + 1, "");  // as ctest, a run that is repeated
    std::snprintf(time, sizeof time, "%6.2f sec", t.seconds);
    std::string name = t.name + " ";
    name += std::string(width + 4 > name.size() ? width + 4 - name.size() : 0, '.');
    const std::string text = std::string(count) + " Test " + index_text(t) + " " + name + status + time + "\n";
    log << text;
    if (!o.quiet) std::fputs(text.c_str(), stdout);
  }

  void start_line(const Test& t) const {
    if (!o.quiet) std::printf("%*s Start %*d: %s\n", static_cast<int>(2 * std::to_string(total).size() + 1), "", digits, t.number, t.name.c_str());
  }

  void begin_message(const Running& r) {
    const Test& t = *r.test;
    if (o.quiet) return;
    start_line(t);
    if (!o.verbose) return;
    std::string cmd;
    for (const std::string& a : t.command) cmd += " \"" + a + "\"";
    std::printf("\n%d: Test command:%s\n%d: Working Directory: %s\n", t.number, cmd.c_str(), t.number, working_directory(t).c_str());
    const Strings env = t.list("ENVIRONMENT");
    if (!env.empty()) {
      std::printf("%d: Environment variables: \n", t.number);
      for (const std::string& e : env) std::printf("%d:  %s\n", t.number, e.c_str());
    }
  }

  // REPEATS: whether another run of the test follows one with this status
  template <class F>
  bool finish(Running& r, int status, F repeats) {
    Test& t = *r.test;
    t.seconds = std::chrono::duration<double>(r.end - r.begin).count();
    const std::string said = judge(t, r, status);
    t.output = r.output;
    if (o.verbose && !o.quiet) {
      for (std::size_t from = 0; from < r.output.size();) {
        std::size_t to = r.output.find('\n', from);
        if (to == std::string::npos) to = r.output.size();
        std::printf("%d: %s\n", t.number, r.output.substr(from, to - from).c_str());
        from = to + 1;
      }
    }
    log << "\n" << t.name << " output:\n" << r.output << "\n";
    const bool again = repeats(t);
    line(t, said, again);
    if (t.status == Status::Failed && o.output_on_failure && !o.verbose) {
      std::fputs(r.output.c_str(), stdout);
      if (r.output.empty() || r.output.back() != '\n') std::fputs("\n", stdout);
    }
    std::fflush(stdout);
    if (t.status == Status::Failed && o.stop_on_failure && !again) stop = true;
    return again;
  }

  void not_run(Test& t, const std::string& why, const std::string& status, const std::string& message = "", Status s = Status::NotRun) {
    t.status = s;
    t.why = why;
    t.output = s == Status::Disabled ? "Disabled" : message;
    t.reason = message.rfind("Could not find executable ", 0) == 0   ? "Unable to find executable"
               : message.rfind("Unable to find required file", 0) == 0 ? "Required Files Missing"
               : message.rfind("Failed test dependencies", 0) == 0     ? "Fixture dependency failed"
                                                                        : "";
    if (t.reason == "Unable to find executable") t.output = "Unable to find executable: " + message.substr(26);
    start_line(t);
    if (!message.empty() && !o.quiet) std::printf("%s\n", message.c_str());
    if (message.rfind("Could not find executable ", 0) == 0 && !o.quiet) std::printf("Unable to find executable: %s\n", message.c_str() + 26);
    line(t, status);
  }

  // The selected tests a test waits for: its DEPENDS, the setups of the fixtures it requires, and for a cleanup every
  // test that sets up or requires its fixture.
  std::vector<std::vector<std::size_t>> dependencies() {
    std::vector<std::vector<std::size_t>> deps(tests.size());
    std::map<std::string, std::size_t> by_name;
    std::map<std::string, std::vector<std::size_t>> setup, required;
    for (std::size_t i = 0; i < tests.size(); ++i) {
      if (!tests[i].selected) continue;
      by_name[tests[i].name] = i;
      for (const std::string& f : tests[i].list("FIXTURES_SETUP")) setup[f].push_back(i);
      for (const std::string& f : tests[i].list("FIXTURES_REQUIRED")) required[f].push_back(i);
    }
    for (std::size_t i = 0; i < tests.size(); ++i) {
      if (!tests[i].selected) continue;
      for (const std::string& n : tests[i].list("DEPENDS"))
        if (auto it = by_name.find(n); it != by_name.end() && it->second != i) deps[i].push_back(it->second);
      for (const std::string& f : tests[i].list("FIXTURES_REQUIRED"))
        for (std::size_t k : setup[f])
          if (k != i) deps[i].push_back(k);
      for (const std::string& f : tests[i].list("FIXTURES_CLEANUP")) {
        for (std::size_t k : setup[f])
          if (k != i) deps[i].push_back(k);
        for (std::size_t k : required[f])
          if (k != i) deps[i].push_back(k);
      }
    }
    return deps;
  }

  void run() {
    const auto deps = dependencies();
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < tests.size(); ++i)
      if (tests[i].selected)
        order.push_back(i), width = std::max(width, tests[i].name.size()), digits = static_cast<int>(std::to_string(tests[i].number).size());
    total = static_cast<int>(order.size());
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return tests[a].number_of("COST", 0) > tests[b].number_of("COST", 0); });
    std::vector<Running> running;
    std::set<std::string> locks;
    std::map<std::size_t, int> runs;  // how many times --repeat has run a test
    int used = 0;
    auto slots = [&](const Test& t) { return std::max(1, std::min(o.jobs, static_cast<int>(t.number_of("PROCESSORS", 1)))); };
    for (;;) {
      bool progressed = false;
      for (std::size_t i : order) {
        Test& t = tests[i];
        if (t.status != Status::Pending || stop || used >= o.jobs) continue;  // in turn, when there is room
        bool ready = true;
        for (std::size_t d : deps[i])
          if (tests[d].status == Status::Pending || tests[d].status == Status::Running) ready = false;
        if (!ready) continue;
        std::string broken;  // a fixture whose setup did not pass
        for (const std::string& f : t.list("FIXTURES_REQUIRED"))
          for (std::size_t d : deps[i]) {
            const Strings s = tests[d].list("FIXTURES_SETUP");
            if (std::find(s.begin(), s.end(), f) != s.end() && tests[d].status != Status::Passed) broken = tests[d].name;
          }
        if (t.on("DISABLED")) {
          not_run(t, "Disabled", "***Not Run (Disabled) ", "", Status::Disabled);
          progressed = true;
          continue;
        }
        if (!broken.empty()) {
          not_run(t, "Not Run", "***Not Run ", "Failed test dependencies: " + broken);
          progressed = true;
          continue;
        }
        const Strings lock = t.list("RESOURCE_LOCK");
        const bool alone = t.on("RUN_SERIAL");
        if (used + slots(t) > o.jobs || (alone && !running.empty())) continue;
        if (std::any_of(running.begin(), running.end(), [](const Running& r) { return r.test->on("RUN_SERIAL"); })) continue;
        if (std::any_of(lock.begin(), lock.end(), [&](const std::string& l) { return locks.count(l) != 0; })) continue;
        std::string missing;
        for (const std::string& f : t.list("REQUIRED_FILES"))
          if (!fs::exists(f[0] == '/' ? f : working_directory(t) + "/" + f)) missing = f;
        const std::string program = t.command.empty() ? "" : program_of(t);
        if (!missing.empty() || program.empty()) {
          not_run(t, "Not Run", "***Not Run ",
                  missing.empty() ? "Could not find executable " + (t.command.empty() ? std::string() : t.command[0])
                                  : "Unable to find required file: " + missing);
          progressed = true;
          continue;
        }
        Running r;
        r.test = &t;
        start(r, program);
        const double limit = t.number_of("TIMEOUT", o.timeout);
        r.end = limit > 0 ? r.begin + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(limit)) : Clock::time_point::max();
        t.status = Status::Running;
        used += slots(t);
        locks.insert(lock.begin(), lock.end());
        begin_message(r);
        running.push_back(std::move(r));
        progressed = true;
      }
      if (running.empty()) {
        if (progressed) continue;
        break;  // done, stopped, or what is left depends on itself
      }
      std::vector<pollfd> fds;
      for (const Running& r : running)
        if (r.fd >= 0) fds.push_back(pollfd{r.fd, POLLIN, 0});
      poll(fds.data(), fds.size(), 10);
      for (std::size_t k = 0; k < running.size();) {
        Running& r = running[k];
        drain(r);
        int status = 0;
        pid_t done = waitpid(r.pid, &status, WNOHANG);
        if (done == 0 && Clock::now() >= r.end) {
          kill(-r.pid, SIGKILL);
          r.timed_out = true;
          done = waitpid(r.pid, &status, 0);
        }
        if (done == 0) {
          ++k;
          continue;
        }
        drain(r);  // what is there now: a process the test left behind does not hold the run
        if (r.fd >= 0) close(r.fd);
        const std::size_t i = static_cast<std::size_t>(r.test - tests.data());
        used -= slots(*r.test);
        for (const std::string& l : r.test->list("RESOURCE_LOCK")) locks.erase(l);
        r.end = Clock::now();
        const int n = ++runs[i];
        const bool again = finish(r, status, [&](const Test& t) {
          return n < o.repeat && ((o.mode == Options::UntilFail && t.status == Status::Passed) ||
                                  (o.mode == Options::UntilPass && t.status == Status::Failed) ||
                                  (o.mode == Options::AfterTimeout && r.timed_out));
        });
        if (again) r.test->status = Status::Pending;
        running.erase(running.begin() + static_cast<std::ptrdiff_t>(k));
      }
    }
    if (!stop)
      for (std::size_t i : order)
        if (tests[i].status == Status::Pending) not_run(tests[i], "Not Run", "***Not Run ");
  }

  static std::string xml(const std::string& s, bool attribute = true) {
    std::string out;
    for (const char c : s) {
      if (c == '&') out += "&amp;";
      else if (c == '<') out += "&lt;";
      else if (c == '>') out += "&gt;";
      else if (c == '"' && attribute) out += "&quot;";
      else if (static_cast<unsigned char>(c) >= 0x20 || c == '\n' || c == '\t' || c == '\r') out += c;
    }
    return out;
  }

  // --output-junit: the file ctest writes, for the tests that were selected.
  void junit(const std::string& path, double seconds, std::time_t started_at) const {
    int count = 0, failures = 0, disabled = 0, skipped = 0;
    for (const Test& t : tests) {
      if (!t.selected) continue;
      ++count;
      if (t.status == Status::Failed) ++failures;
      if (t.status == Status::Disabled) ++disabled;
      if (t.status == Status::Skipped || t.status == Status::NotRun) ++skipped;
    }
    char when[32] = "";
    std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", std::localtime(&started_at));
    std::ofstream f(path);
    f << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<testsuite name=\"(empty)\"\n\ttests=\"" << count << "\"\n\tfailures=\"" << failures
      << "\"\n\tdisabled=\"" << disabled << "\"\n\tskipped=\"" << skipped << "\"\n\thostname=\"\"\n\ttime=\"" << static_cast<long>(seconds)
      << "\"\n\ttimestamp=\"" << when << "\"\n\t>\n";
    for (const Test& t : tests) {
      if (!t.selected) continue;
      const char* status = t.status == Status::Passed ? "run" : t.status == Status::Failed ? "fail"
                           : t.status == Status::Disabled ? "disabled" : "notrun";
      f << "\t<testcase name=\"" << xml(t.name) << "\" classname=\"" << xml(t.name) << "\" time=\"" << t.seconds << "\" status=\"" << status << "\">\n";
      if (t.status == Status::Failed) f << "\t\t<failure message=\"" << xml(t.why) << "\"/>\n";
      if (t.status == Status::Skipped || t.status == Status::NotRun) f << "\t\t<skipped message=\"" << xml(t.reason) << "\"/>\n";
      const Strings labels = t.list("LABELS");
      if (labels.empty()) f << "\t\t<properties/>\n";
      else {
        std::string all;
        for (const std::string& l : labels) all += (all.empty() ? "" : ";") + l;
        f << "\t\t<properties>\n\t\t\t<property name=\"cmake_labels\" value=\"" << xml(all) << "\"/>\n\t\t</properties>\n";
      }
      f << "\t\t<system-out>" << xml(t.output, false) << "</system-out>\n\t</testcase>\n";
    }
    f << "</testsuite>\n";
    if (!f) fail("cannot write " + path);
  }

  int summary(double seconds) {
    int passed = 0, failed = 0, skipped = 0, skipped_runs = 0;
    std::map<std::string, std::pair<double, int>> labels;
    for (const Test& t : tests) {
      if (t.status == Status::Passed) ++passed;
      if (t.status == Status::Failed || t.status == Status::NotRun) ++failed;
      if (t.status == Status::Skipped || t.status == Status::Disabled) ++skipped;
      if (t.status == Status::Skipped) ++skipped_runs;
      if (t.selected)
        for (const std::string& l : t.list("LABELS")) {
          auto& sum = labels[l];
          if (t.status != Status::Pending) sum.first += t.seconds, ++sum.second;
        }
    }
    if (failed) {
      std::ofstream last("Testing/Temporary/LastTestsFailed.log");
      for (const Test& t : tests)
        if (t.status == Status::Failed || t.status == Status::NotRun) last << t.number << ":" << t.name << "\n";
    } else
      std::remove("Testing/Temporary/LastTestsFailed.log");
    if (o.quiet) return failed ? 8 : 0;
    const int run = passed + failed + skipped_runs;  // a skipped test counts as one that did not fail, a disabled one not at all
    float percent = run ? static_cast<float>(passed + skipped_runs) * 100.f / static_cast<float>(run) : 100.f;
    if (failed && percent > 99) percent = 99;
    std::printf("\n%.0f%% tests passed, %d tests failed out of %d\n", percent, failed, run);
    if (!labels.empty()) {
      std::size_t w = 0;
      for (const auto& l : labels) w = std::max(w, l.first.size());
      std::printf("\nLabel Time Summary:\n");
      for (const auto& l : labels)
        std::printf("%-*s    = %6.2f sec*proc (%d test%s)\n", static_cast<int>(w), l.first.c_str(), l.second.first, l.second.second,
                    l.second.second > 1 ? "s" : "");
    }
    std::printf("\nTotal Test time (real) = %6.2f sec\n", seconds);
    if (skipped) {
      std::printf("\nThe following tests did not run:\n");
      for (const Test& t : tests)
        if (t.status == Status::Skipped || t.status == Status::Disabled) std::printf("\t%3d - %s (%s)\n", t.number, t.name.c_str(), t.why.c_str());
    }
    if (failed) {
      std::printf("\nThe following tests FAILED:\n");
      for (const Test& t : tests)
        if (t.status == Status::Failed || t.status == Status::NotRun) {
          std::printf("\t%3d - %s (%s)\n", t.number, t.name.c_str(), t.why.c_str());
        }
      std::fflush(stdout);
      std::fprintf(stderr, "Errors while running CTest\n");
      if (!o.output_on_failure && !o.verbose)
        std::fprintf(stderr, "Output from these tests are in: %s/Testing/Temporary/LastTest.log\n"
                             "Use \"--rerun-failed --output-on-failure\" to re-run the failed cases verbosely.\n",
                     fs::current_path().c_str());
      return 8;
    }
    return 0;
  }
};

// ---- --build-and-test -------------------------------------------------------------------------------------------------

int run_in(const std::string& dir, const Strings& argv) {
  std::fflush(nullptr);
  const pid_t pid = fork();
  if (pid < 0) fail("fork: " + std::string(std::strerror(errno)));
  if (pid == 0) {
    std::vector<char*> v;
    for (const std::string& a : argv) v.push_back(const_cast<char*>(a.c_str()));
    v.push_back(nullptr);
    if (!dir.empty() && chdir(dir.c_str()) != 0) _exit(127);
    execvp(v[0], v.data());
    std::fprintf(stderr, "%s: %s\n", v[0], std::strerror(errno));
    _exit(127);
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// ctest --build-and-test <source> <build> ...: configures and builds with this program's cmake, then runs the command.
int build_and_test(const Strings& args) {
  std::string source, binary;
  Strings configure, targets, command;
  bool clean = true;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    auto value = [&] {
      if (i + 1 >= args.size()) fail(a + " needs a value");
      return args[++i];
    };
    if (a == "--build-and-test") source = value(), binary = value();
    else if (a == "--build-generator") {
      if (const std::string g = value(); g != "Ninja") fail("Could not create named generator " + g + ": only Ninja is supported.");
    } else if (a == "--build-makeprogram") configure.push_back("-DCMAKE_MAKE_PROGRAM=" + value());
    else if (a == "--build-target") targets.push_back(value());
    else if (a == "--build-project" || a == "--build-exe-dir" || a == "--build-config" || a == "--test-timeout" || a == "--build-generator-platform" ||
             a == "--build-generator-toolset" || a == "--build-config-sample")
      value();
    else if (a == "-C") {
      if (i + 1 < args.size() && !starts(args[i + 1], "--")) ++i;
    } else if (a == "--build-noclean") clean = false;
    else if (a == "--build-two-config" || a == "--build-run-dir") continue;
    else if (a == "--build-options") {
      while (i + 1 < args.size() && !starts(args[i + 1], "--build-") && args[i + 1] != "--test-command") configure.push_back(args[++i]);
    } else if (a == "--test-command") {
      command.assign(args.begin() + static_cast<std::ptrdiff_t>(i + 1), args.end());
      break;
    } else fail("unknown option " + a);
  }
  std::error_code ec;
  const fs::path self = fs::read_symlink("/proc/self/exe", ec);
  const std::string cmake = (self.parent_path() / "nfcmake").string();
  fs::create_directories(binary);
  Strings step{cmake, "-S", source, "-B", binary};
  step.insert(step.end(), configure.begin(), configure.end());
  if (run_in("", step) != 0) return 1;
  step = {cmake, "--build", binary};
  if (clean) step.push_back("--clean-first");
  for (const std::string& t : targets) step.push_back("--target"), step.push_back(t);
  if (run_in("", step) != 0) return 1;
  if (command.empty()) return 0;
  Test t;
  t.dir = fs::absolute(binary).string();
  t.command = command;
  const std::string program = program_of(t);
  if (program.empty()) {
    std::fprintf(stderr, "Could not find path to executable, perhaps it was not built: %s\n", command[0].c_str());
    return 1;
  }
  command[0] = program;
  return run_in(t.dir, command);
}

// ctest --preset: a test preset's directory and options, before those of the command line.
Strings preset_options(const Strings& args) {
  Strings rest;
  std::string preset;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--preset" && i + 1 < args.size()) preset = args[++i];
    else if (starts(args[i], "--preset=")) preset = args[i].substr(9);
    else rest.push_back(args[i]);
  }
  if (preset.empty()) return args;
  const nfpresets::Preset p = nfpresets::load(fs::current_path().string(), "test", preset);
  for (const auto& [name, value] : p.environment) setenv(name.c_str(), value.c_str(), 1);
  Strings out;
  auto give = [&](const char* path, const char* option) {
    if (const std::string v = p.get(path); !v.empty()) out.push_back(option), out.push_back(v);
  };
  auto flag = [&](const char* path, const char* option) {
    if (p.get(path) == "TRUE") out.push_back(option);
  };
  give("binaryDir", "--test-dir");
  give("configuration", "-C");
  flag("output/outputOnFailure", "--output-on-failure");
  flag("output/quiet", "-Q");
  if (const std::string v = p.get("output/verbosity"); v == "verbose" || v == "extra") out.push_back("-V");
  give("output/outputJUnitFile", "--output-junit");
  give("execution/jobs", "-j");
  give("execution/timeout", "--timeout");
  flag("execution/stopOnFailure", "--stop-on-failure");
  give("execution/noTestsAction", "--no-tests");
  give("filter/include/name", "-R");
  give("filter/include/label", "-L");
  give("filter/exclude/name", "-E");
  give("filter/exclude/label", "-LE");
  for (std::size_t i = 0; i + 1 < out.size(); ++i)
    if (out[i] == "--no-tests") out[i] += "=" + out[i + 1], out.erase(out.begin() + static_cast<std::ptrdiff_t>(i) + 1);
  out.insert(out.end(), rest.begin(), rest.end());
  return out;
}

Options parse_options(const Strings& args) {
  Options o;
  auto env = [](const char* n) { const char* v = std::getenv(n); return std::string(v ? v : ""); };
  o.output_on_failure = State::is_true(env("CTEST_OUTPUT_ON_FAILURE"));
  if (const std::string j = env("CTEST_PARALLEL_LEVEL"); !j.empty()) o.jobs = std::atoi(j.c_str());
  auto processors = [] { return static_cast<int>(std::max(1u, std::thread::hardware_concurrency())); };
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    auto value = [&] {
      if (i + 1 >= args.size()) fail(a + " needs a value");
      return args[++i];
    };
    auto number_follows = [&] { return i + 1 < args.size() && !args[i + 1].empty() && args[i + 1].find_first_not_of("0123456789") == std::string::npos; };
    if (a == "-N" || a == "--show-only") o.show_only = true;
    else if (a == "-V" || a == "--verbose" || a == "-VV" || a == "--extra-verbose") o.verbose = true;
    else if (a == "-Q" || a == "--quiet") o.quiet = true;
    else if (a == "--output-on-failure") o.output_on_failure = true;
    else if (a == "--stop-on-failure") o.stop_on_failure = true;
    else if (a == "--rerun-failed") o.rerun_failed = true;
    else if (a == "-R" || a == "--tests-regex") o.include.push_back(value());
    else if (a == "-E" || a == "--exclude-regex") o.exclude.push_back(value());
    else if (a == "-L" || a == "--label-regex") o.include_labels.push_back(value());
    else if (a == "-LE" || a == "--label-exclude") o.exclude_labels.push_back(value());
    else if (a == "--test-dir") o.dir = value();
    else if (a == "--output-junit") o.junit = value();
    else if (a == "-C" || a == "--build-config") o.config = value();
    else if (a == "--timeout") o.timeout = std::atof(value().c_str());
    else if (a == "-j" || a == "--parallel") o.jobs = number_follows() ? std::atoi(args[++i].c_str()) : processors();
    else if (starts(a, "-j")) o.jobs = std::atoi(a.c_str() + 2);
    else if (starts(a, "--parallel=")) o.jobs = std::atoi(a.c_str() + 11);
    else if (starts(a, "--no-tests=")) o.no_tests = a.substr(11);
    else if (a == "--repeat") {
      const std::string v = value();
      const std::size_t colon = v.find(':');
      const std::string mode = v.substr(0, colon);
      o.repeat = colon == std::string::npos ? 0 : std::atoi(v.c_str() + colon + 1);
      o.mode = mode == "until-fail" ? Options::UntilFail : mode == "until-pass" ? Options::UntilPass
               : mode == "after-timeout" ? Options::AfterTimeout : Options::Once;
      if (o.mode == Options::Once || o.repeat < 1) fail("--repeat given invalid value: " + v);
    } else if (a == "--force-new-ctest-process" || a == "--progress") {
    } else fail("unknown option " + a);
  }
  if (o.jobs < 1) o.jobs = 1;
  return o;
}

}  // namespace

int ctest_main(const Strings& args) {
  if (args.size() == 1 && args[0] == "--version") {
    std::printf("ctest version 3.28.0 (nfcast-cmake)\n");
    return 0;
  }
  if (std::find(args.begin(), args.end(), "--build-and-test") != args.end()) return build_and_test(args);
  Options o;
  try {
    o = parse_options(preset_options(args));
  } catch (const nfpresets::Unusable& u) {
    fail(u.message);
  } catch (const std::string& why) {
    fail(why);
  }
  if (!o.dir.empty()) {
    std::error_code ec;
    fs::current_path(o.dir, ec);
    if (ec) fail("failed to change directory to " + o.dir + ": " + ec.message());
  }
  const std::string here = fs::current_path().string();
  if (!o.quiet) std::printf("Test project %s\n", here.c_str());
  Loader loader;
  loader.read(here, o.config);
  std::vector<Test>& tests = loader.tests;
  // as ctest numbers them: -E takes a test out of the list, -R and -L only out of the run
  tests.erase(std::remove_if(tests.begin(), tests.end(), [&](const Test& t) { return matches(o.exclude, t.name); }), tests.end());
  for (std::size_t i = 0; i < tests.size(); ++i) tests[i].number = static_cast<int>(i + 1);
  std::set<std::string> last_failed;
  if (o.rerun_failed) {
    std::ifstream f("Testing/Temporary/LastTestsFailed.log");
    for (std::string l; std::getline(f, l);) last_failed.insert(l);
  }
  select(tests, o, last_failed);
  const int chosen = static_cast<int>(std::count_if(tests.begin(), tests.end(), [](const Test& t) { return t.selected; }));
  if (o.show_only) {
    int w = 1;
    for (const Test& t : tests)
      if (t.selected) w = static_cast<int>(std::to_string(t.number).size());
    for (const Test& t : tests)
      if (t.selected) {
        const std::string n = "#" + std::to_string(t.number) + ":";
        std::printf("  Test %*s %s%s\n", w + 2, n.c_str(), t.name.c_str(), t.on("DISABLED") ? " (Disabled)" : "");
      }
    std::printf("\nTotal Tests: %d\n", chosen);
    return 0;
  }
  if (!chosen) {
    std::fflush(stdout);
    std::fprintf(stderr, "No tests were found!!!\n");
    return o.no_tests == "error" ? 8 : 0;
  }
  fs::create_directories("Testing/Temporary");
  Runner runner{tests, o, std::ofstream("Testing/Temporary/LastTest.log")};
  const std::time_t started_at = std::time(nullptr);
  const auto begin = Clock::now();
  runner.run();
  const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
  if (!o.junit.empty()) runner.junit(o.junit, seconds, started_at);
  return runner.summary(seconds);
}
