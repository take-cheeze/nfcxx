#include "config.h"
#include "diagnostic.h"
#include "edg_tidy_bridge.h"
#include "tier1_checks.h"
#include "tier2_checks.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace edgtidy;

struct CliOptions {
  std::string checks_arg;
  std::string werror_arg;
  std::string build_path;
  bool list_checks = false;
  bool fix = false;
  bool force_semantic = false;
  bool force_fast = false;
  int jobs = 1;
  std::vector<std::string> files;
  std::vector<std::string> extra_compiler_args;
  bool has_double_dash = false;
};

void print_usage() {
  std::cerr
      << "Usage: edg-tidy [options] <file> ... [-- <compiler-args>]\n"
      << "Options:\n"
      << "  --checks=<glob-list>              Comma-separated list of globs (e.g. -*,bugprone-*)\n"
      << "  --warnings-as-errors=<glob-list>  Upgrades warnings matching globs to errors\n"
      << "  --list-checks                     List all enabled checks and exit\n"
      << "  --fix                             Apply suggested fixes in-place\n"
      << "  --semantic                        Run Tier 1 + Tier 2 (EDG IL semantic checks)\n"
      << "  --fast                            Run Tier 1 (fast raw-lexer checks) only\n"
      << "  -p <build-path>                   Path to compile_commands.json (or its directory)\n"
      << "  -j <N>                            Run N parallel worker processes\n"
      << "  -h, --help                        Show this help\n";
}

bool ends_with(const std::string &s, const char *suffix) {
  size_t slen = std::strlen(suffix);
  return s.size() >= slen && s.compare(s.size() - slen, slen, suffix) == 0;
}

void detect_language(const std::string &path,
                     const std::vector<std::string> &flags,
                     bool &is_cpp,
                     bool &is_cuda) {
  is_cuda = ends_with(path, ".cu") || ends_with(path, ".cuh");
  if (ends_with(path, ".c")) {
    is_cpp = false;
  } else {
    is_cpp = true;
  }
  for (size_t i = 0; i < flags.size(); ++i) {
    if (flags[i] == "-x" && i + 1 < flags.size()) {
      if (flags[i + 1] == "c") is_cpp = false;
      else if (flags[i + 1] == "c++") is_cpp = true;
      else if (flags[i + 1] == "cuda") { is_cpp = true; is_cuda = true; }
    } else if (flags[i].rfind("-std=", 0) == 0) {
      std::string s = flags[i].substr(5);
      if (s.find("++") != std::string::npos) is_cpp = true;
      else if (!s.empty() && (s[0] == 'c' || s.rfind("gnu", 0) == 0)) is_cpp = false;
    }
  }
}

std::string find_edg_base_dir() {
  if (const char *env = std::getenv("EDG_TIDY_BASE")) {
    if (env[0] != '\0') return std::string(env);
  }
  char exe_path[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
  if (n > 0) {
    exe_path[n] = '\0';
    std::string dir(exe_path);
    size_t slash = dir.find_last_of('/');
    if (slash != std::string::npos) {
      std::string candidate = dir.substr(0, slash) + "/edg-base";
      struct stat st;
      if (stat(candidate.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        return candidate;
      }
    }
  }
  return {};
}

struct FileResult {
  std::string output;
  bool had_error = false;
  bool had_io_error = false;
};

FileResult process_single_file(const std::string &file_path,
                               const CliOptions &opts,
                               const CompileDatabase &cdb,
                               const std::string &edg_base_dir) {
  FileResult res;
  SourceBuffer buf;
  if (!buf.load(file_path)) {
    res.output = "edg-tidy: error: cannot read file '" + file_path + "'\n";
    res.had_io_error = true;
    return res;
  }

  /* Discover .clang-tidy config and build CheckFilter + WarningsAsErrors filter */
  ClangTidyConfig cfg = discover_clang_tidy_config(file_path);

  CheckFilter check_filter;
  if (cfg.found && !cfg.checks.empty()) {
    check_filter.add_rules(cfg.checks);
  }
  if (!opts.checks_arg.empty()) {
    check_filter.add_rules(opts.checks_arg);
  }

  CheckFilter werror_filter;
  if (cfg.found && !cfg.warnings_as_errors.empty()) {
    werror_filter.add_rules(cfg.warnings_as_errors);
  }
  if (!opts.werror_arg.empty()) {
    werror_filter.add_rules(opts.werror_arg);
  }

  /* Gather compiler flags from compile_commands.json + `-- <args>` */
  std::vector<std::string> flags;
  CompileCommand cc;
  if (cdb.loaded()) {
    cc = cdb.lookup(file_path);
    if (cc.found) {
      flags.insert(flags.end(), cc.args.begin(), cc.args.end());
    }
  }
  if (!opts.extra_compiler_args.empty()) {
    auto cli_flags = extract_compiler_flags(opts.extra_compiler_args, "");
    flags.insert(flags.end(), cli_flags.begin(), cli_flags.end());
  }

  bool is_cpp = true, is_cuda = false;
  detect_language(file_path, flags, is_cpp, is_cuda);

  bool run_semantic = false;
  if (opts.force_fast) {
    run_semantic = false;
  } else if (opts.force_semantic || cdb.loaded() || opts.has_double_dash) {
    run_semantic = true;
  }

  std::vector<Diagnostic> diags;

  /* Tier 1: fast raw-lexer checks */
  bool any_tier1 = false;
  for (const auto &ci : all_checks()) {
    if (ci.tier == 1 && check_filter.is_enabled(ci.name)) {
      any_tier1 = true;
      break;
    }
  }
  any_tier1 |= check_filter.is_enabled("readability-identifier-length") ||
               check_filter.is_enabled("modernize-use-trailing-return-type");
  if (any_tier1) {
    edg_tidy_cxx_year = 0;
    for (const std::string &f : flags) {
      if (f.rfind("-std=", 0) != 0) continue;
      edg_tidy_cxx_year = 2017;
      for (const char *later : {"2a", "20", "2b", "23", "2c", "26"}) {
        if (f.find(std::string("++") + later) != std::string::npos) edg_tidy_cxx_year = 2020;
      }
    }
    EdgRawToken *tokens = nullptr;
    size_t tok_count = 0;
    edg_tidy_lex_file(file_path.c_str(), is_cpp ? 1 : 0, is_cuda ? 1 : 0,
                      &tokens, &tok_count);
    run_tier1_checks(buf, tokens, tok_count, is_cpp, check_filter, diags);
    edg_tidy_free_tokens(tokens, tok_count);
  }

  /* Tier 2: semantic EDG IL checks */
  if (run_semantic) {
    run_tier2_checks(buf, is_cpp, is_cuda, flags, edg_base_dir, check_filter, diags);
  }

  /* Filter NOLINT / NOLINTNEXTLINE suppressions and apply WarningsAsErrors */
  std::vector<Diagnostic> active;
  active.reserve(diags.size());
  for (auto &d : diags) {
    if (buf.is_suppressed(d.line, d.check)) continue;
    const std::string shown = check_filter.reported_name(d.check);
    if (shown != d.check) {
      if (buf.is_suppressed(d.line, shown)) continue;
      d.check = shown;
      /* clang-tidy words this one differently under its newer name. */
      const size_t word = d.message.find("more effective overload");
      if (shown == "performance-prefer-single-char-overloads" && word != std::string::npos) {
        d.message.replace(word, 14, "more efficient");
      }
    }
    if (!werror_filter.empty() && werror_filter.is_enabled(d.check, false)) {
      d.is_error = true;
      res.had_error = true;
    }
    active.push_back(std::move(d));
  }

  std::sort(active.begin(), active.end(), [](const Diagnostic &a, const Diagnostic &b) {
    if (a.line != b.line) return a.line < b.line;
    if (a.col != b.col) return a.col < b.col;
    return a.check < b.check;
  });

  std::ostringstream out;
  std::vector<FixIt> all_fixes;
  for (const auto &d : active) {
    out << format_diagnostic(d) << "\n";
    if (opts.fix && !d.fixes.empty()) {
      all_fixes.insert(all_fixes.end(), d.fixes.begin(), d.fixes.end());
    }
  }

  if (opts.fix && !all_fixes.empty()) {
    std::string fixed = buf.text;
    size_t applied = apply_fixes(fixed, std::move(all_fixes));
    if (applied > 0) {
      std::ofstream wf(file_path, std::ios::binary | std::ios::trunc);
      if (wf) {
        wf.write(fixed.data(), static_cast<std::streamsize>(fixed.size()));
      }
    }
  }

  res.output = out.str();
  return res;
}

}  // namespace

int main(int argc, char **argv) {
  CliOptions opts;
  bool after_dash = false;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (after_dash) {
      opts.extra_compiler_args.push_back(a);
      continue;
    }
    if (a == "--") {
      after_dash = true;
      opts.has_double_dash = true;
      continue;
    }
    if (a == "-h" || a == "--help") {
      print_usage();
      return 0;
    }
    if (a == "--list-checks") {
      opts.list_checks = true;
      continue;
    }
    if (a == "--fix" || a == "-fix") {
      opts.fix = true;
      continue;
    }
    if (a == "--semantic") {
      opts.force_semantic = true;
      opts.force_fast = false;
      continue;
    }
    if (a == "--fast") {
      opts.force_fast = true;
      opts.force_semantic = false;
      continue;
    }
    if (a.rfind("--checks=", 0) == 0) {
      if (!opts.checks_arg.empty()) opts.checks_arg += ",";
      opts.checks_arg += a.substr(9);
      continue;
    }
    if (a == "--checks" && i + 1 < argc) {
      if (!opts.checks_arg.empty()) opts.checks_arg += ",";
      opts.checks_arg += argv[++i];
      continue;
    }
    if (a.rfind("--warnings-as-errors=", 0) == 0) {
      if (!opts.werror_arg.empty()) opts.werror_arg += ",";
      opts.werror_arg += a.substr(21);
      continue;
    }
    if (a == "--warnings-as-errors" && i + 1 < argc) {
      if (!opts.werror_arg.empty()) opts.werror_arg += ",";
      opts.werror_arg += argv[++i];
      continue;
    }
    if (a == "-p" && i + 1 < argc) {
      opts.build_path = argv[++i];
      continue;
    }
    if (a.rfind("-p=", 0) == 0) {
      opts.build_path = a.substr(3);
      continue;
    }
    if (a == "-j" && i + 1 < argc) {
      opts.jobs = std::max(1, std::atoi(argv[++i]));
      continue;
    }
    if (a.rfind("-j", 0) == 0 && a.size() > 2 && std::isdigit(static_cast<unsigned char>(a[2]))) {
      opts.jobs = std::max(1, std::atoi(a.c_str() + 2));
      continue;
    }
    if (!a.empty() && a[0] == '-') {
      std::cerr << "edg-tidy: unknown option: " << a << "\n";
      return 2;
    }
    opts.files.push_back(a);
  }

  if (opts.list_checks) {
    CheckFilter f;
    std::string probe = opts.files.empty() ? "." : opts.files[0];
    ClangTidyConfig cfg = discover_clang_tidy_config(probe);
    if (cfg.found && !cfg.checks.empty()) f.add_rules(cfg.checks);
    if (!opts.checks_arg.empty()) f.add_rules(opts.checks_arg);
    std::cout << "Enabled checks:\n";
    for (const auto &ci : all_checks()) {
      if (f.is_enabled(ci.name)) {
        std::cout << "    " << ci.name << "\n";
      }
    }
    return 0;
  }

  if (opts.files.empty()) {
    print_usage();
    return 2;
  }

  CompileDatabase cdb;
  if (!opts.build_path.empty()) {
    if (!cdb.load_from_path(opts.build_path)) {
      std::cerr << "edg-tidy: warning: could not load compile_commands.json from '"
                << opts.build_path << "'\n";
    }
  }

  std::string edg_base_dir = find_edg_base_dir();
  bool any_error = false;

  if (opts.jobs <= 1 || opts.files.size() <= 1) {
    for (const auto &f : opts.files) {
      FileResult r = process_single_file(f, opts, cdb, edg_base_dir);
      if (!r.output.empty()) {
        std::cout << r.output;
      }
      if (r.had_error || r.had_io_error) any_error = true;
    }
    return any_error ? 1 : 0;
  }

  /* Pre-warm host toolchain discovery once before fork() if semantic mode may run. */
  if (!opts.force_fast && (opts.force_semantic || cdb.loaded() || opts.has_double_dash)) {
    warmup_host_toolchain();
  }

  /* Parallel execution using fork() workers (EDG's global state is per-process). */
  int max_workers = std::min(opts.jobs, static_cast<int>(opts.files.size()));
  struct Worker {
    pid_t pid = -1;
    int read_fd = -1;
    size_t file_idx = 0;
  };
  std::vector<std::string> outputs(opts.files.size());
  std::vector<Worker> active;
  size_t next_idx = 0;

  auto collect_one = [&](size_t slot) {
    Worker w = active[slot];
    active.erase(active.begin() + static_cast<std::ptrdiff_t>(slot));
    char buf[4096];
    ssize_t n;
    while ((n = read(w.read_fd, buf, sizeof(buf))) > 0) {
      outputs[w.file_idx].append(buf, static_cast<size_t>(n));
    }
    close(w.read_fd);
    int status = 0;
    waitpid(w.pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      any_error = true;
    }
  };

  while (next_idx < opts.files.size() || !active.empty()) {
    while (static_cast<int>(active.size()) < max_workers && next_idx < opts.files.size()) {
      int pipefd[2];
      if (pipe(pipefd) != 0) {
        /* Fallback to in-process on pipe failure */
        FileResult r = process_single_file(opts.files[next_idx], opts, cdb, edg_base_dir);
        outputs[next_idx] = std::move(r.output);
        if (r.had_error || r.had_io_error) any_error = true;
        ++next_idx;
        continue;
      }
      std::cout.flush();
      std::cerr.flush();
      pid_t pid = fork();
      if (pid == 0) {
        close(pipefd[0]);
        FileResult r = process_single_file(opts.files[next_idx], opts, cdb, edg_base_dir);
        const char *p = r.output.data();
        size_t rem = r.output.size();
        while (rem > 0) {
          ssize_t wn = write(pipefd[1], p, rem);
          if (wn <= 0) break;
          p += wn;
          rem -= static_cast<size_t>(wn);
        }
        close(pipefd[1]);
        _exit((r.had_error || r.had_io_error) ? 1 : 0);
      } else if (pid > 0) {
        close(pipefd[1]);
        active.push_back(Worker{pid, pipefd[0], next_idx});
        ++next_idx;
      } else {
        close(pipefd[0]);
        close(pipefd[1]);
        FileResult r = process_single_file(opts.files[next_idx], opts, cdb, edg_base_dir);
        outputs[next_idx] = std::move(r.output);
        if (r.had_error || r.had_io_error) any_error = true;
        ++next_idx;
      }
    }
    if (!active.empty()) {
      collect_one(0);
    }
  }

  for (const auto &s : outputs) {
    if (!s.empty()) std::cout << s;
  }
  return any_error ? 1 : 0;
}
