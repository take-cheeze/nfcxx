#include "config.h"
#include "diagnostic.h"
#include "fixes.h"
#include "include_cleaner.h"
#include "include_cycle.h"
#include "macros.h"
#include "edg_tidy_bridge.h"
#include "tier1_checks.h"
#include "tier2_checks.h"
#include "yaml.h"

#include <unordered_set>
#include <algorithm>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <tuple>
#include <vector>

namespace {

using namespace edgtidy;

struct LineFilterEntry {
  std::string name;
  std::vector<std::pair<long, long>> lines;
};

struct CliOptions {
  std::string checks_arg;
  std::string werror_arg;
  std::string build_path;
  bool list_checks = false;
  bool dump_config = false;
  bool explain_config = false;
  bool verify_config = false;
  bool allow_no_checks = false;
  bool fix = false;
  bool fix_errors = false;
  bool quiet = false;
  bool force_semantic = false;
  bool force_fast = false;
  int jobs = 1;
  std::optional<bool> use_color;
  std::optional<bool> system_headers;
  std::optional<std::string> config_text;
  std::optional<std::string> config_file;
  std::optional<std::string> header_filter;
  std::optional<std::string> exclude_header_filter;
  std::optional<std::string> format_style;
  std::string export_fixes;
  std::vector<LineFilterEntry> line_filter;
  std::vector<std::string> extra_args, extra_args_before, removed_args;
  std::vector<std::string> files;
  std::vector<std::string> extra_compiler_args;
  bool has_double_dash = false;
};

const char *const kUsage =
    "Usage: edg-tidy [options] <file> ... [-- <compiler-args>]\n"
    "Options (one or two dashes, `--opt=value` or `--opt value`; @file reads arguments):\n"
    "  --checks=<glob-list>              Comma-separated list of globs (e.g. -*,bugprone-*)\n"
    "  --warnings-as-errors=<glob-list>  Upgrades warnings matching globs to errors\n"
    "  --config=<yaml>                   Configuration, instead of .clang-tidy files\n"
    "  --config-file=<path>              Like --config, read from a file\n"
    "  --dump-config                     Print the effective configuration and exit\n"
    "  --explain-config                  Say where each enabled check is enabled\n"
    "  --verify-config                   Report unknown checks and options in the configuration\n"
    "  --list-checks                     List all enabled checks and exit\n"
    "  --allow-no-checks                 Do not fail when no check is enabled\n"
    "  --header-filter=<regex>           Report headers matching it (default '.*')\n"
    "  --exclude-header-filter=<regex>   ...except those matching this\n"
    "  --system-headers                  Report system headers too\n"
    "  --line-filter=<json>              [{\"name\":\"f.cc\",\"lines\":[[1,9]]}]\n"
    "  --fix                             Apply suggested fixes, unless there are compile errors\n"
    "  --fix-errors                      Apply fixes even with compile errors\n"
    "  --fix-notes                       Same as --fix (edg-tidy has no notes)\n"
    "  --format-style=<style>            clang-format the fixed lines (none, file, llvm, ...)\n"
    "  --export-fixes=<file>             Write diagnostics and fixes as YAML\n"
    "  --extra-arg=<arg>                 Append a compiler argument\n"
    "  --extra-arg-before=<arg>          Prepend a compiler argument\n"
    "  --removed-arg=<arg>               Remove a compiler argument\n"
    "  --quiet                           No summary of suppressed warnings and errors\n"
    "  --use-color[=false]               Color diagnostics (default: when writing to a terminal)\n"
    "  --semantic                        Run Tier 1 + Tier 2 (EDG IL semantic checks)\n"
    "  --fast                            Run Tier 1 (fast raw-lexer checks) only\n"
    "  -p <build-path>                   Path to compile_commands.json (or its directory)\n"
    "  -j <N>                            Run N parallel worker processes\n"
    "  --version                         Print the version\n"
    "  -h, --help                        Show this help\n";

void print_usage(std::ostream &out = std::cerr) { out << kUsage; }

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

std::string absolute_path(const std::string &p) {
  char buf[PATH_MAX];
  if (realpath(p.c_str(), buf) != nullptr) return buf;
  if (!p.empty() && p[0] == '/') return p;
  if (getcwd(buf, sizeof(buf)) != nullptr) return std::string(buf) + "/" + p;
  return p;
}

struct Finding {
  Diagnostic d;
  std::string path; /* absolute, of d.file */
  size_t offset = 0;
  bool werror = false;
};

struct FileResult {
  std::vector<Finding> findings;
  std::string errors; /* for stderr */
  bool failed = false;
  bool compile_error = false;
  bool crashed = false; /* the front end died during the semantic checks */
  size_t nolint_count = 0;
  size_t line_filtered = 0;
};

/* The configuration for `file`: --config/--config-file or the .clang-tidy files,
   with the command line on top. */
bool effective_config(const std::string &file, const CliOptions &opts, ClangTidyConfig &cfg,
                      std::string &error) {
  if (opts.config_text || opts.config_file) {
    std::string text, source = "command-line option '-config'";
    if (opts.config_text) {
      text = *opts.config_text;
    } else {
      std::ifstream in(*opts.config_file, std::ios::binary);
      if (!in) {
        error = "Error: can't read config-file '" + *opts.config_file + "'\n";
        return false;
      }
      std::ostringstream ss;
      ss << in.rdbuf();
      text = ss.str();
      source = absolute_path(*opts.config_file);
    }
    if (!parse_clang_tidy_config(text, source, true, cfg, error)) {
      error += "\nError: invalid configuration specified.\n";
      return false;
    }
    if (cfg.inherit_parent) {
      ClangTidyConfig parent = discover_clang_tidy_config(file);
      auto join = [](const std::string &a, const std::string &b) {
        return a.empty() ? b : b.empty() ? a : a + "," + b;
      };
      cfg.checks = join(parent.checks, cfg.checks);
      cfg.warnings_as_errors = join(parent.warnings_as_errors, cfg.warnings_as_errors);
      if (!cfg.header_filter) cfg.header_filter = parent.header_filter;
      cfg.options.insert(parent.options.begin(), parent.options.end());
    }
  } else {
    cfg = discover_clang_tidy_config(file);
  }
  if (opts.header_filter) cfg.header_filter = opts.header_filter;
  if (opts.exclude_header_filter) cfg.exclude_header_filter = opts.exclude_header_filter;
  if (opts.system_headers) cfg.system_headers = opts.system_headers;
  if (opts.use_color) cfg.use_color = opts.use_color;
  if (opts.format_style) cfg.format_style = opts.format_style;
  auto extend = [](std::vector<std::string> &a, const std::vector<std::string> &b) {
    a.insert(a.end(), b.begin(), b.end());
  };
  extend(cfg.extra_args, opts.extra_args);
  extend(cfg.extra_args_before, opts.extra_args_before);
  extend(cfg.removed_args, opts.removed_args);
  return true;
}

CheckFilter make_filter(const std::string &from_config, const std::string &from_cli) {
  CheckFilter f;
  if (!from_config.empty()) f.add_rules(from_config);
  if (!from_cli.empty()) f.add_rules(from_cli);
  return f;
}

std::vector<std::string> enabled_checks(const CheckFilter &filter) {
  std::vector<std::string> names;
  for (const auto &ci : all_checks()) {
    if (filter.is_enabled(ci.name)) names.push_back(ci.name);
  }
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}

std::vector<std::string> compiler_flags(const CliOptions &opts, const ClangTidyConfig &cfg,
                                        const CompileCommand &cc) {
  auto extract = [&](std::vector<std::string> raw, const std::string &dir) {
    for (const auto &r : cfg.removed_args) raw.erase(std::remove(raw.begin(), raw.end(), r), raw.end());
    return extract_compiler_flags(raw, dir);
  };
  std::vector<std::string> flags = extract_compiler_flags(cfg.extra_args_before, cc.directory);
  auto extend = [&](const std::vector<std::string> &b) { flags.insert(flags.end(), b.begin(), b.end()); };
  if (cc.found) extend(extract(cc.raw, cc.directory));
  extend(extract(opts.extra_compiler_args, ""));
  extend(extract_compiler_flags(cfg.extra_args, cc.directory));
  /* The front end is not told of OpenMP; the pragma check is. */
  edg_tidy_openmp = false;
  for (const std::vector<std::string> *args :
       {&cfg.extra_args_before, &cc.raw, &opts.extra_compiler_args, &cfg.extra_args}) {
    for (const std::string &a : *args) edg_tidy_openmp |= a == "-fopenmp" || a.rfind("-fopenmp=", 0) == 0;
  }
  edg_tidy_threadsafe_statics = true;
  for (const std::vector<std::string> *args :
       {&cfg.extra_args_before, &cc.raw, &opts.extra_compiler_args, &cfg.extra_args}) {
    for (const std::string &a : *args) {
      if (a == "-fno-threadsafe-statics") ::edg_tidy_threadsafe_statics = false;
    }
  }
  return flags;
}

/* clang-tidy reports these in the main file only, whatever the header filter. */
bool main_file_only(const Diagnostic &d) {
  return d.check == "llvmlibc-implementation-in-namespace" || d.check == "misc-unused-using-decls" ||
         d.check == "misc-use-internal-linkage";
}

struct Header {
  std::string path;
  bool system = false;
};

/* A command running with its stdout in a memory file, so that it can run
   while we do something else. */
struct Running {
  pid_t pid = -1;
  int fd = -1;
};

Running start(const std::vector<std::string> &args) {
  Running r;
  r.fd = memfd_create("edg-tidy", MFD_CLOEXEC);
  if (r.fd < 0) return r;
  std::cout.flush();
  r.pid = fork();
  if (r.pid == 0) {
    dup2(r.fd, 1);
    if (FILE *null = std::fopen("/dev/null", "w")) dup2(fileno(null), 2);
    std::vector<char *> argv;
    for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  return r;
}

bool finish(const Running &r, std::string &out) {
  int status = 0;
  const bool ok = r.pid > 0 && waitpid(r.pid, &status, 0) == r.pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
  struct stat st;
  if (r.fd >= 0 && fstat(r.fd, &st) == 0 && st.st_size > 0) {
    const size_t had = out.size();
    out.resize(had + static_cast<size_t>(st.st_size));
    size_t got = 0;
    ssize_t n;
    while (got < static_cast<size_t>(st.st_size) &&
           (n = pread(r.fd, &out[had + got], static_cast<size_t>(st.st_size) - got, static_cast<off_t>(got))) > 0) {
      got += static_cast<size_t>(n);
    }
    out.resize(had + got);
  }
  if (r.fd >= 0) close(r.fd);
  return ok;
}

/* The commands started ahead, and what each command gave: a file's
   preprocessed text is wanted by several checks. */
std::map<std::vector<std::string>, Running> started;
std::map<std::vector<std::string>, std::pair<bool, std::string>> captured;

void prefetch(const std::vector<std::string> &args) {
  if (captured.count(args) == 0 && started.count(args) == 0) started.emplace(args, start(args));
}

/* Stdout of `args`, or false if it did not run or failed. */
bool capture(const std::vector<std::string> &args, std::string &out) {
  auto had = captured.find(args);
  if (had == captured.end()) {
    prefetch(args);
    std::pair<bool, std::string> result;
    result.first = finish(started[args], result.second);
    started.erase(args);
    had = captured.emplace(args, std::move(result)).first;
  }
  out += had->second.second;
  return had->second.first;
}

/* Forgets what was captured; the files may have changed. */
void drop_captures() {
  std::string unused;
  for (const auto &[args, r] : started) finish(r, unused);
  started.clear();
  captured.clear();
}

/* The -I and the system directories of the flags, and the --preinclude files. */
void include_dirs(const std::vector<std::string> &flags, std::vector<std::string> &user_dirs,
                  std::vector<std::string> &sys_dirs, std::vector<std::string> &preincludes) {
  for (size_t i = 0; i < flags.size(); ++i) {
    const std::string &f = flags[i];
    if (f == "-I" && i + 1 < flags.size()) user_dirs.push_back(flags[++i]);
    else if (f.rfind("-I", 0) == 0 && f.size() > 2) user_dirs.push_back(f.substr(2));
    else if (f.rfind("--sys_include=", 0) == 0) sys_dirs.push_back(f.substr(14));
    else if (f == "--preinclude" && i + 1 < flags.size()) preincludes.push_back(flags[++i]);
  }
}

/* The headers `file` includes that can be found next to it or on -I/-isystem. */
std::vector<Header> scan_includes(const std::string &file, const std::vector<std::string> &flags) {
  std::vector<std::string> user_dirs, sys_dirs, preincludes;
  include_dirs(flags, user_dirs, sys_dirs, preincludes);
  std::vector<Header> found;
  std::set<std::string> seen = {absolute_path(file)};
  std::vector<Header> todo = {{absolute_path(file), false}};
  auto add = [&](const std::string &candidate, bool system) {
    struct stat st;
    if (stat(candidate.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    const Header h{absolute_path(candidate), system};
    if (seen.insert(h.path).second) {
      found.push_back(h);
      todo.push_back(h);
    }
    return true;
  };
  for (const auto &p : preincludes) add(p, false);
  while (!todo.empty()) {
    const Header from = todo.back();
    todo.pop_back();
    std::ifstream in(from.path);
    std::string line;
    while (std::getline(in, line)) {
      size_t p = line.find_first_not_of(" \t");
      if (p == std::string::npos || line[p] != '#') continue;
      p = line.find_first_not_of(" \t", p + 1);
      if (p == std::string::npos || line.compare(p, 7, "include") != 0) continue;
      p = line.find_first_not_of(" \t", p + 7);
      if (p == std::string::npos || (line[p] != '"' && line[p] != '<')) continue;
      const bool quoted = line[p] == '"';
      const size_t end = line.find(quoted ? '"' : '>', p + 1);
      if (end == std::string::npos) continue;
      const std::string name = line.substr(p + 1, end - p - 1);
      if (!name.empty() && name[0] == '/') {
        add(name, from.system);
        continue;
      }
      if (quoted && add(from.path.substr(0, from.path.find_last_of('/') + 1) + name, from.system)) continue;
      bool ok = false;
      for (const auto &d : user_dirs) {
        if ((ok = add(d + "/" + name, from.system))) break;
      }
      for (size_t i = 0; !ok && i < sys_dirs.size(); ++i) ok = add(sys_dirs[i] + "/" + name, true);
    }
  }
  return found;
}

/* The host preprocessor's command line for `file`, with `mode` as what to make. */
std::vector<std::string> host_preprocessor(const std::vector<std::string> &mode, const std::string &file, bool is_cpp,
                                           const std::vector<std::string> &flags) {
  std::vector<std::string> args = {is_cpp ? "g++" : "gcc"};
  args.insert(args.end(), mode.begin(), mode.end());
  args.insert(args.end(), {"-x", is_cpp ? "c++" : "c"});
  for (size_t i = 0; i < flags.size(); ++i) {
    const std::string &f = flags[i];
    if (f.rfind("--sys_include=", 0) == 0) {
      args.push_back("-isystem");
      args.push_back(f.substr(14));
    } else if (f == "--preinclude" && i + 1 < flags.size()) {
      args.push_back("-include");
      args.push_back(flags[++i]);
    } else if (f == "-x" && i + 1 < flags.size()) {
      ++i;
    } else {
      args.push_back(f);
    }
  }
  args.push_back(file);
  return args;
}

/* The scan ignores #if, so ask the host preprocessor which of them are read. */
void keep_preprocessed(std::vector<Header> &headers, const std::string &file, bool is_cpp,
                       const std::vector<std::string> &flags) {
  const std::vector<std::string> args = host_preprocessor({"-M", "-MG"}, file, is_cpp, flags);
  std::string out;
  if (!capture(args, out)) return;
  std::set<std::string> deps;
  std::string word;
  for (size_t i = 0; i <= out.size(); ++i) {
    if (i < out.size() && out[i] == '\\' && i + 1 < out.size() && out[i + 1] == ' ') {
      word += out[++i];
    } else if (i == out.size() || std::isspace(static_cast<unsigned char>(out[i])) || out[i] == '\\') {
      if (!word.empty()) deps.insert(absolute_path(word));
      word.clear();
    } else {
      word += out[i];
    }
  }
  headers.erase(std::remove_if(headers.begin(), headers.end(),
                               [&](const Header &h) { return !deps.count(h.path); }),
                headers.end());
}

/* clang has no code in a conditional branch the preprocessor leaves out, so
   the token checks' findings there are not reported.  The host preprocessor is
   run only when a finding lies inside some `#if`. */
class InactiveBranches {
 public:
  InactiveBranches(const std::string &file, bool is_cpp, const std::vector<std::string> &flags)
      : file_(file), is_cpp_(is_cpp), flags_(flags) {}

  void drop(const SourceBuffer &buf, std::vector<Diagnostic> &diags) {
    const std::vector<std::pair<uint32_t, uint32_t>> found = branches(buf.text);
    if (found.empty()) return;
    const std::string path = absolute_path(buf.path);
    const auto dead = [&](const Diagnostic &d) {
      /* It reads comments, which the preprocessor does not remove from dead branches. */
      if (d.check == "misc-misleading-bidirectional") return false;
      return dead_line(found, path, d.line);
    };
    diags.erase(std::remove_if(diags.begin(), diags.end(), dead), diags.end());
  }

  /* Whether `name` is in what another file contributes to this translation
     unit: renaming it in this one would part the two. */
  bool used_elsewhere(const std::string &name) {
    if (!load()) return true;
    const auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    for (size_t p = others_.find(name); p != std::string::npos; p = others_.find(name, p + 1)) {
      if ((p == 0 || !part(others_[p - 1])) && !part(others_[p + name.size()])) return true;
    }
    return false;
  }

  /* A fix's edits in such a branch: clang-tidy has nothing to edit there. */
  void drop_edits(const SourceBuffer &buf, std::vector<FixIt> &fixes) {
    const std::vector<std::pair<uint32_t, uint32_t>> found = branches(buf.text);
    if (found.empty()) return;
    const std::string path = absolute_path(buf.path);
    fixes.erase(std::remove_if(fixes.begin(), fixes.end(),
                               [&](const FixIt &f) {
                                 if (!f.file.empty()) return false;
                                 const auto next = std::upper_bound(buf.line_offsets.begin(), buf.line_offsets.end(), f.offset);
                                 return dead_line(found, path, static_cast<uint32_t>(next - buf.line_offsets.begin()));
                               }),
                fixes.end());
  }

 private:
  bool dead_line(const std::vector<std::pair<uint32_t, uint32_t>> &found, const std::string &path, uint32_t line) {
    for (const auto &[first, last] : found) {
      if (line < first || line > last || !load()) continue;
      const std::set<uint32_t> &live = active_[path];
      const auto it = live.lower_bound(first);
      if (it == live.end() || *it > last) return true;
    }
    return false;
  }

  /* The first and last lines of each branch of a conditional. */
  static std::vector<std::pair<uint32_t, uint32_t>> branches(const std::string &text) {
    std::vector<std::pair<uint32_t, uint32_t>> found;
    std::vector<uint32_t> open;
    uint32_t line = 0;
    bool comment = false;
    for (size_t p = 0; p < text.size();) {
      size_t e = text.find('\n', p);
      if (e == std::string::npos) e = text.size();
      ++line;
      size_t i = p;
      while (i < e && (text[i] == ' ' || text[i] == '\t')) ++i;
      if (!comment && i < e && text[i] == '#') {
        ++i;
        while (i < e && (text[i] == ' ' || text[i] == '\t')) ++i;
        const bool closes = text.compare(i, 5, "endif") == 0 || text.compare(i, 4, "else") == 0 ||
                            text.compare(i, 4, "elif") == 0;
        if (closes && !open.empty()) {
          if (line > open.back() + 1) found.emplace_back(open.back() + 1, line - 1);
          open.pop_back();
        }
        if (text.compare(i, 2, "if") == 0 || (closes && text.compare(i, 5, "endif") != 0)) open.push_back(line);
      }
      for (size_t k = p; k + 1 < e; ++k) {
        if (comment && text[k] == '*' && text[k + 1] == '/') comment = false, ++k;
        else if (!comment && text[k] == '/' && text[k + 1] == '/') break;
        else if (!comment && text[k] == '/' && text[k + 1] == '*') comment = true, ++k;
      }
      p = e + 1;
    }
    return found;
  }

  /* The lines of each file that the preprocessed text has something from. */
  bool load() {
    if (loaded_) return ok_;
    loaded_ = true;
    std::string out;
    ok_ = capture(host_preprocessor({"-E", "-dD", "-dI"}, file_, is_cpp_, flags_), out);
    std::map<std::string, std::string> names;
    std::set<uint32_t> *lines = nullptr;
    uint32_t line = 0;
    for (size_t p = 0; ok_ && p < out.size();) {
      size_t e = out.find('\n', p);
      if (e == std::string::npos) e = out.size();
      if (out.compare(p, 2, "# ") == 0 && p + 2 < e && std::isdigit(static_cast<unsigned char>(out[p + 2]))) {
        line = static_cast<uint32_t>(std::strtoul(out.c_str() + p + 2, nullptr, 10));
        const size_t a = out.find('"', p), b = a < e ? out.find('"', a + 1) : std::string::npos;
        if (b != std::string::npos && b < e) {
          const std::string name = out.substr(a + 1, b - a - 1);
          auto it = names.find(name);
          if (it == names.end()) it = names.emplace(name, absolute_path(name)).first;
          lines = &active_[it->second];
        }
      } else {
        if (lines != nullptr && out.find_first_not_of(" \t\r", p) < e) lines->insert(line);
        if (lines != nullptr && lines != &active_[absolute_path(file_)]) others_.append(out, p, e - p + 1);
        ++line;
      }
      p = e + 1;
    }
    return ok_;
  }

  const std::string file_;
  const bool is_cpp_;
  const std::vector<std::string> flags_;
  bool loaded_ = false, ok_ = false;
  std::map<std::string, std::set<uint32_t>> active_;
  std::string others_; /* the preprocessed text of the files included */
};

bool regex_found(const std::optional<std::string> &pattern, const std::string &path, bool def) {
  if (!pattern) return def;
  if (pattern->empty()) return false;
  try {
    return std::regex_search(path, std::regex(*pattern, std::regex::extended));
  } catch (const std::regex_error &) {
    return false;
  }
}

bool line_passes(const std::vector<LineFilterEntry> &filter, const std::string &path, long line) {
  if (filter.empty()) return true;
  for (const auto &e : filter) {
    if (path.size() < e.name.size() || path.compare(path.size() - e.name.size(), e.name.size(), e.name) != 0) {
      continue;
    }
    if (e.lines.empty()) return true;
    for (const auto &r : e.lines) {
      if (line >= r.first && line <= r.second) return true;
    }
    return false;
  }
  return false;
}

/* Writes the parameter's own name in place of `unused` in the finding that
   follows the routine `hint` names, where the name is known elsewhere. */
void use_parameter_names(const SourceBuffer &buf, const Diagnostic &hint, std::vector<Diagnostic> &diags) {
  std::vector<std::string> names;
  for (size_t at = 0, comma; (comma = hint.hint.find(',', at)) != std::string::npos; at = comma + 1) {
    names.push_back(hint.hint.substr(at, comma - at));
  }
  const size_t from = buf.offset_of(hint.line, hint.col);
  const size_t open = buf.text.find('(', from);
  if (open == std::string::npos || buf.text.find_first_of(";{", from) < open) return;
  size_t index = 0, p = open + 1;
  int depth = 0;
  for (Diagnostic &d : diags) {
    if (d.check != "readability-named-parameter") continue;
    for (FixIt &f : d.fixes) {
      for (; p < f.offset && depth >= 0; ++p) {
        const char c = buf.text[p];
        if (c == '(' || c == '<' || c == '[' || c == '{') ++depth;
        else if (c == ')' || c == '>' || c == ']' || c == '}') --depth;
        else if (c == ',' && depth == 0) ++index;
      }
      /* Past the list's end: another routine's finding. */
      if (p == f.offset && depth == 0 && index < names.size() && !names[index].empty()) {
        f.replacement = " /*" + names[index] + "*/";
      }
    }
  }
}

/* Applies NOLINT, renaming, WarningsAsErrors and --line-filter to one file's diagnostics. */
void finish_diags(const SourceBuffer &buf, std::vector<Diagnostic> &diags, const CliOptions &opts,
                  const CheckFilter &check_filter, const CheckFilter &werror_filter, FileResult &res,
                InactiveBranches *inactive = nullptr) {
  if ((opts.fix || !opts.export_fixes.empty()) &&
      std::any_of(diags.begin(), diags.end(), [](const Diagnostic &d) { return wants_synthesized_fix(d.check); })) {
    synthesize_fixes(buf, code_tokens(buf, true), diags);
    for (Diagnostic &d : diags) {
      if (d.check != "bugprone-reserved-identifier" || d.fixes.empty()) continue;
      const size_t a = d.message.find('\''), b = a == std::string::npos ? a : d.message.find('\'', a + 1);
      if (inactive == nullptr || b == std::string::npos || inactive->used_elsewhere(d.message.substr(a + 1, b - a - 1))) {
        d.fixes.clear();
      } else {
        inactive->drop_edits(buf, d.fixes);
      }
    }
  }
  ignore_macros(buf, diags);
  const std::string path = absolute_path(buf.path);
  auto keep = [&](Diagnostic &d, bool werror) {
    /* --line-filter does not hide a broken NOLINT block. */
    if (d.check != "clang-tidy-nolint" && !line_passes(opts.line_filter, path, d.line)) {
      ++res.line_filtered;
      return;
    }
    if (d.is_error || werror) res.failed = true;
    Finding f;
    f.offset = buf.offset_of(d.line, d.col);
    f.path = path;
    f.werror = werror;
    d.is_error = d.is_error || werror;
    f.d = std::move(d);
    res.findings.push_back(std::move(f));
  };
  std::vector<std::regex> allowed_names;
  for (const std::string &pattern : option_list("bugprone-reserved-identifier", "AllowedIdentifiers", "")) {
    try {
      allowed_names.emplace_back(pattern);
    } catch (const std::regex_error &) {
    }
  }
  auto allowed = [&](const Diagnostic &d) {
    if (allowed_names.empty() || d.check != "bugprone-reserved-identifier") return false;
    const size_t from = d.message.find('\''), to = d.message.find('\'', from + 1);
    if (from == std::string::npos || to == std::string::npos) return false;
    const std::string name = d.message.substr(from + 1, to - from - 1);
    return std::any_of(allowed_names.begin(), allowed_names.end(),
                       [&](const std::regex &r) { return std::regex_match(name, r); });
  };
  for (auto &d : diags) {
    if (allowed(d)) continue;
    std::vector<std::string> names = check_filter.reported_names(d.check);
    if (d.check == "bugprone-signed-char-misuse" && d.message.find("comparison between") != std::string::npos) {
      d.not_alias = "cert-str34-c"; /* it does not look at comparisons */
    }
    if (d.not_alias != nullptr) {
      names.erase(std::remove(names.begin(), names.end(), d.not_alias), names.end());
    }
    if (d.only_alias != nullptr) {
      const bool named = std::find(names.begin(), names.end(), d.only_alias) != names.end();
      names.assign(named ? 1 : 0, d.only_alias);
    }
    if (names.empty()) continue;
    /* NOLINT takes out the names it lists; the diagnostic goes when none is left. */
    names.erase(std::remove_if(names.begin(), names.end(),
                               [&](const std::string &n) { return buf.is_suppressed(d.line, n); }),
                names.end());
    if (names.empty()) {
      ++res.nolint_count;
      continue;
    }
    /* clang-tidy words this one differently under its newer name, so it is a diagnostic of its own. */
    const std::string single = "performance-prefer-single-char-overloads";
    const size_t word = d.message.find("more effective overload");
    const auto newer = std::find(names.begin(), names.end(), single);
    if (word != std::string::npos && newer != names.end()) {
      names.erase(newer);
      Diagnostic other = d;
      other.check = single;
      other.message.replace(word, 14, "more efficient");
      const bool werror = !werror_filter.empty() && werror_filter.is_enabled(single, false);
      keep(other, werror);
      if (names.empty()) continue;
    }
    bool werror = false;
    std::string joined;
    for (const std::string &n : names) {
      werror |= !werror_filter.empty() && werror_filter.is_enabled(n, false);
      joined += (joined.empty() ? "" : ",") + n;
    }
    d.check = joined;
    keep(d, werror);
  }
  for (const auto &e : buf.nolint_errors) {
    Diagnostic d{buf.path, e.line, e.col, "clang-tidy-nolint", e.message, {}, true};
    keep(d, false);
  }
}

/* The names of the function-like macros that the headers of `file` define: no
   number in their arguments is magic.  System headers are not searched. */
std::unordered_set<std::string> function_macros_of_includes(const std::string &file,
                                                            const std::vector<std::string> &flags) {
  std::unordered_set<std::string> names = {"assert"};
  for (const Header &h : scan_includes(file, flags)) {
    if (h.system) continue;
    std::ifstream in(h.path);
    std::string line;
    while (std::getline(in, line)) {
      size_t p = line.find_first_not_of(" \t");
      if (p == std::string::npos || line[p] != '#') continue;
      p = line.find_first_not_of(" \t", p + 1);
      if (p == std::string::npos || line.compare(p, 6, "define") != 0) continue;
      p = line.find_first_not_of(" \t", p + 6);
      size_t e = p;
      while (e < line.size() && (std::isalnum(static_cast<unsigned char>(line[e])) || line[e] == '_')) ++e;
      if (e != p && e < line.size() && line[e] == '(') names.insert(line.substr(p, e - p));
    }
  }
  return names;
}

bool run_token_checks(const SourceBuffer &buf, bool is_cpp, bool is_cuda,
                      const std::vector<std::string> &flags, const CheckFilter &filter,
                      std::vector<Diagnostic> &diags) {
  bool any = false;
  for (const auto &ci : all_checks()) {
    if (ci.tier == 1 && filter.is_enabled(ci.name)) {
      any = true;
      break;
    }
  }
  any |= filter.is_enabled("readability-identifier-length") ||
         filter.is_enabled("modernize-use-trailing-return-type") ||
         filter.is_enabled("bugprone-switch-missing-default-case") || filter.is_enabled("bugprone-sizeof-expression") ||
         filter.is_enabled("cert-arr39-c");
  any |= token_fallback(filter);
  if (!any) return false;
  /* The language level decides which token checks apply. */
  edg_tidy_cxx_year = 0;
  edg_tidy_cxx_pre17 = false;
  for (const std::string &f : flags) {
    if (f.rfind("-std=", 0) != 0) continue;
    edg_tidy_cxx_year = 2017;
    for (const char *earlier : {"++98", "++03", "++0x", "++11", "++1y", "++14"}) {
      edg_tidy_cxx_pre17 = edg_tidy_cxx_pre17 || f.find(earlier) != std::string::npos;
    }
    for (const char *later : {"2a", "20", "2b", "23", "2c", "26"}) {
      if (f.find(std::string("++") + later) != std::string::npos) edg_tidy_cxx_year = 2020;
    }
    for (const char *later : {"2b", "23", "2c", "26"}) {
      if (f.find(std::string("++") + later) != std::string::npos) edg_tidy_cxx_year = 2023;
    }
  }
  EdgRawToken *tokens = nullptr;
  size_t tok_count = 0;
  edg_tidy_lex_file(buf.path.c_str(), is_cpp ? 1 : 0, is_cuda ? 1 : 0, &tokens, &tok_count);
  std::unordered_set<std::string> header_macros;
  if (filter.is_enabled("readability-magic-numbers")) header_macros = function_macros_of_includes(buf.path, flags);
  run_tier1_checks(buf, tokens, tok_count, is_cpp, filter, diags, header_macros);
  edg_tidy_free_tokens(tokens, tok_count);
  return true;
}

/* A worker or a child sends results to its parent as length-prefixed fields. */
void put(std::string &out, const std::string &s) {
  out += std::to_string(s.size()) + ":" + s;
}
void put(std::string &out, size_t n) { put(out, std::to_string(n)); }

struct Reader {
  const std::string &s;
  size_t pos = 0;
  std::string str() {
    const size_t colon = s.find(':', pos);
    if (colon == std::string::npos) {
      pos = s.size();
      return {};
    }
    const size_t n = std::strtoull(s.c_str() + pos, nullptr, 10);
    pos = colon + 1 + n;
    return s.substr(colon + 1, n);
  }
  size_t num() { return std::strtoull(str().c_str(), nullptr, 10); }
};

void put_diag(std::string &out, const Diagnostic &d) {
  put(out, d.file);
  put(out, d.line);
  put(out, d.col);
  put(out, d.check);
  put(out, d.message);
  put(out, d.is_error);
  put(out, d.hint);
  put(out, std::string(d.not_alias ? d.not_alias : ""));
  put(out, std::string(d.only_alias ? d.only_alias : ""));
  put(out, d.fixes.size());
  for (const auto &fix : d.fixes) {
    put(out, fix.offset);
    put(out, fix.length);
    put(out, fix.replacement);
    put(out, fix.file);
  }
}

Diagnostic get_diag(Reader &in) {
  Diagnostic d;
  d.file = in.str();
  d.line = static_cast<uint32_t>(in.num());
  d.col = static_cast<uint32_t>(in.num());
  d.check = in.str();
  d.message = in.str();
  d.is_error = in.num() != 0;
  d.hint = in.str();
  static std::set<std::string> aliases; /* Diagnostic keeps a pointer to the name */
  auto alias = [&]() -> const char * {
    const std::string name = in.str();
    return name.empty() ? nullptr : aliases.insert(name).first->c_str();
  };
  d.not_alias = alias();
  d.only_alias = alias();
  for (size_t m = in.num(), j = 0; j < m; ++j) {
    FixIt fix;
    fix.offset = in.num();
    fix.length = in.num();
    fix.replacement = in.str();
    fix.file = in.str();
    d.fixes.push_back(fix);
  }
  return d;
}

/* Everything written to `fd`. */
std::string drain(int fd) {
  std::string data;
  char buf[4096];
  ssize_t n;
  while ((n = read(fd, buf, sizeof(buf))) > 0) data.append(buf, static_cast<size_t>(n));
  return data;
}

void write_all(int fd, const std::string &data) {
  const char *p = data.data();
  size_t rem = data.size();
  while (rem > 0) {
    const ssize_t n = write(fd, p, rem);
    if (n <= 0) break;
    p += n;
    rem -= static_cast<size_t>(n);
  }
}

std::string how_it_died(int status) {
  if (WIFSIGNALED(status)) {
    const int sig = WTERMSIG(status);
    return "crashed (signal " + std::to_string(sig) + ", " + strsignal(sig) + ")";
  }
  return "exited unexpectedly (status " + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1) + ")";
}

/* Seconds of CPU time that the front end may take on one file, so that a loop in
   it cannot hang edg-tidy; EDG_TIDY_SEMANTIC_TIMEOUT changes it, 0 removes it. */
rlim_t semantic_cpu_limit() {
  const char *env = std::getenv("EDG_TIDY_SEMANTIC_TIMEOUT");
  if (env == nullptr || *env == '\0') return 300;
  return static_cast<rlim_t>(std::strtoul(env, nullptr, 10));
}

/* The kernel ends this process at the limit. The soft and hard limits are the
   same because EDG catches the SIGXCPU of a soft one. */
void limit_cpu_time(rlim_t seconds) {
  struct rlimit lim;
  if (seconds == 0 || getrlimit(RLIMIT_CPU, &lim) != 0) return;
  if (lim.rlim_max != RLIM_INFINITY) seconds = std::min(seconds, lim.rlim_max);
  lim.rlim_cur = lim.rlim_max = seconds;
  setrlimit(RLIMIT_CPU, &lim);
}

/* The semantic checks, in a child process: a crash or a hang of the front end
   must not lose the findings made so far. */
void run_semantic_checks(const SourceBuffer &buf, bool is_cpp, bool is_cuda, const std::vector<std::string> &flags,
                         const std::string &edg_base_dir, const CheckFilter &filter,
                         const std::vector<std::string> &headers, std::vector<Diagnostic> &diags, FileResult &res) {
  if (!any_semantic_check(filter) && !filter.is_enabled("misc-include-cleaner")) return;
  warmup_host_toolchain(); /* once, not in every child */
  auto failed = [&](const std::string &why, const std::string &path) {
    res.errors += "edg-tidy: error: the EDG front end " + why + " while analyzing " + path +
                  "; its semantic checks are missing, the token checks are unaffected.\n";
    res.crashed = res.failed = true;
  };
  const rlim_t cpu_limit = semantic_cpu_limit();
  int fd[2];
  pid_t pid = -1;
  if (pipe(fd) == 0) {
    std::cout.flush();
    std::cerr.flush();
    pid = fork();
    if (pid < 0) {
      close(fd[0]);
      close(fd[1]);
    }
  }
  if (pid < 0) {
    failed("could not be started", absolute_path(buf.path));
    return;
  }
  if (pid == 0) {
    close(fd[0]);
    /* For the tests: die as a front-end crash would. */
    if (std::getenv("EDG_TIDY_TEST_CRASH") != nullptr) std::raise(SIGSEGV);
    limit_cpu_time(cpu_limit);
    /* For the tests: loop as a hung front end would. */
    if (std::getenv("EDG_TIDY_TEST_HANG") != nullptr) {
      for (volatile bool hang = true; hang;) {}
    }
    std::vector<Diagnostic> found;
    std::vector<std::string> crashed;
    const bool ok = run_tier2_checks(buf, is_cpp, is_cuda, flags, edg_base_dir, filter, headers, found, crashed);
    std::string out;
    put(out, ok);
    put(out, crashed.size());
    for (const auto &h : crashed) put(out, h);
    put(out, found.size());
    for (const auto &d : found) put_diag(out, d);
    put(out, "end");
    write_all(fd[1], out);
    _exit(0);
  }
  close(fd[1]);
  const std::string data = drain(fd[0]);
  close(fd[0]);
  int status = 0;
  struct rusage usage = {};
  wait4(pid, &status, 0, &usage);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || data.size() < 5 ||
      data.compare(data.size() - 5, 5, "3:end") != 0) {
    const auto cpu = static_cast<rlim_t>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec);
    const bool timed_out = cpu_limit != 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL && cpu + 1 >= cpu_limit;
    failed(timed_out ? "did not finish in " + std::to_string(cpu_limit) + " s of CPU time" : how_it_died(status),
           absolute_path(buf.path));
    return;
  }
  Reader in{data};
  res.compile_error = in.num() == 0;
  if (res.compile_error) res.failed = true;
  for (size_t n = in.num(), i = 0; i < n; ++i) failed("crashed", in.str());
  for (size_t n = in.num(), i = 0; i < n; ++i) {
    Diagnostic d = get_diag(in);
    if (d.check == "@macro") {
      unsigned end_line = 0, end_col = 0;
      sscanf(d.message.c_str(), "%u %u", &end_line, &end_col);
      note_macro_range(d.file, d.line, d.col, end_line, end_col);
    } else {
      diags.push_back(std::move(d));
    }
  }
}

/* The checks again over the file's macros expanded, for the checks told
   to look into them. */
void check_macro_bodies(const SourceBuffer &buf, bool is_cpp, bool is_cuda, const std::vector<std::string> &flags,
                        const std::string &edg_base_dir, bool semantic, const CheckFilter &filter,
                        std::vector<Diagnostic> &diags) {
  bool wanted = false;
  for (const auto &ci : all_checks()) wanted |= filter.is_enabled(ci.name) && wants_macro_bodies(ci.name);
  if (!wanted || buf.text.find("define") == std::string::npos) return;
  const Expansion x = expand_file_macros(buf);
  const size_t dot = buf.path.rfind('.');
  const std::string suffix = dot == std::string::npos ? "" : buf.path.substr(dot);
  const char *dir = getenv("TMPDIR");
  std::string path = std::string(dir ? dir : "/tmp") + "/edg-tidy-XXXXXX" + suffix;
  const int fd = mkstemps(&path[0], static_cast<int>(suffix.size()));
  if (fd < 0) return;
  const bool written = write(fd, x.text.data(), x.text.size()) == static_cast<ssize_t>(x.text.size());
  close(fd);
  SourceBuffer expanded;
  std::vector<Diagnostic> found;
  if (written && expanded.load(path)) {
    run_token_checks(expanded, is_cpp, is_cuda, flags, filter, found);
    if (semantic) {
      /* The copy still finds what the file includes beside itself. */
      std::vector<std::string> with = flags;
      const size_t slash = buf.path.rfind('/');
      with.push_back("-I" + (slash == std::string::npos ? std::string(".") : buf.path.substr(0, slash)));
      FileResult unused;
      run_semantic_checks(expanded, is_cpp, is_cuda, with, edg_base_dir, filter, {}, found, unused);
    }
  }
  unlink(path.c_str());
  /* What a function's size is counted over includes its macros, so those
     findings are the expansion's alone; they sit at the name, not in a macro. */
  const bool sizes = filter.is_enabled("readability-function-size") && wants_macro_bodies("readability-function-size");
  if (sizes) {
    diags.erase(std::remove_if(diags.begin(), diags.end(),
                               [&](const Diagnostic &d) {
                                 return d.file == buf.path && d.check == "readability-function-size";
                               }),
                diags.end());
  }
  for (Diagnostic &d : found) {
    if (d.file != path || d.message == kWithdraw || !wants_macro_bodies(d.check)) continue;
    const size_t at = expanded.offset_of(d.line, d.col);
    if (at >= x.expanded.size() || (!x.expanded[at] && d.check != "readability-function-size")) continue;
    const size_t from = x.origin[at];
    const auto next = std::upper_bound(buf.line_offsets.begin(), buf.line_offsets.end(), from);
    d.file = buf.path;
    d.line = static_cast<uint32_t>(next - buf.line_offsets.begin());
    d.col = static_cast<uint32_t>(from - *(next - 1)) + 1;
    d.fixes.clear();
    if (std::none_of(diags.begin(), diags.end(), [&](const Diagnostic &o) {
          return o.check == d.check && o.line == d.line && o.col == d.col;
        })) {
      diags.push_back(std::move(d));
    }
  }
}

FileResult process_single_file(const std::string &file_path,
                               const CliOptions &opts,
                               const CompileDatabase &cdb,
                               const std::string &edg_base_dir) {
  FileResult res;
  SourceBuffer buf;
  if (!buf.load(file_path)) {
    res.errors = "edg-tidy: error: cannot read file '" + file_path + "'\n";
    res.failed = true;
    return res;
  }

  ClangTidyConfig cfg;
  if (!effective_config(file_path, opts, cfg, res.errors)) {
    res.failed = true;
    return res;
  }
  const CheckFilter check_filter = make_filter(cfg.checks, opts.checks_arg);
  const CheckFilter werror_filter = make_filter(cfg.warnings_as_errors, opts.werror_arg);
  set_check_options(cfg.options, check_filter);

  CompileCommand cc;
  if (cdb.loaded()) cc = cdb.lookup(file_path);
  const std::vector<std::string> flags = compiler_flags(opts, cfg, cc);

  bool is_cpp = true, is_cuda = false;
  detect_language(file_path, flags, is_cpp, is_cuda);

  bool run_semantic = false;
  if (opts.force_fast) {
    run_semantic = false;
  } else if (opts.force_semantic || cdb.loaded() || opts.has_double_dash || !cfg.extra_args.empty() ||
             !cfg.extra_args_before.empty()) {
    run_semantic = true;
  }

  edg_tidy_semantic_run = run_semantic;
  /* The preprocessor runs that will be asked for later start now, beside the
     checks. */
  if (!is_cuda) {
    if (check_filter.is_enabled("misc-include-cleaner")) {
      prefetch(host_preprocessor({"-E", "-dD", "-dI"}, file_path, is_cpp, flags));
    }
    if (check_filter.is_enabled("misc-header-include-cycle")) {
      prefetch(host_preprocessor({"-E", "-dI"}, file_path, is_cpp, flags));
    }
  }
  std::vector<Diagnostic> diags;
  /* Tier 1: fast raw-lexer checks */
  const bool any_tier1 = run_token_checks(buf, is_cpp, is_cuda, flags, check_filter, diags);
  InactiveBranches inactive(file_path, is_cpp, flags);
  if (!is_cuda) inactive.drop(buf, diags);
  /* misc-include-cleaner asks the front end which function each name is. */
  const bool any_tier2 = run_semantic && (any_semantic_check(check_filter) ||
                                          (check_filter.is_enabled("misc-include-cleaner") && !is_cuda));

  /* The headers to report, the same for both tiers. */
  const bool system_headers = cfg.system_headers.value_or(false);
  std::vector<Header> headers;
  if ((any_tier1 || any_tier2) && (!cfg.header_filter || !cfg.header_filter->empty() || system_headers)) {
    headers = scan_includes(file_path, flags);
    headers.erase(std::remove_if(headers.begin(), headers.end(),
                                 [&](const Header &h) {
                                   if (h.system && !system_headers) return true;
                                   return !regex_found(cfg.header_filter, h.path, true) ||
                                          regex_found(cfg.exclude_header_filter, h.path, false);
                                 }),
                  headers.end());
    if (!headers.empty() && !is_cuda) keep_preprocessed(headers, file_path, is_cpp, flags);
  }
  std::vector<std::string> header_paths;
  std::vector<SourceBuffer> header_bufs;
  std::vector<std::vector<Diagnostic>> header_diags;
  for (const Header &h : headers) {
    SourceBuffer hbuf;
    if (!hbuf.load(h.path)) continue;
    header_diags.emplace_back();
    if (any_tier1) run_token_checks(hbuf, is_cpp, is_cuda, flags, check_filter, header_diags.back());
    if (!is_cuda) inactive.drop(hbuf, header_diags.back());
    header_paths.push_back(h.path);
    header_bufs.push_back(std::move(hbuf));
  }

  /* Tier 2: semantic EDG IL checks, after the token checks, which leave notes
     for them. */
  if (any_tier2) {
    std::vector<Diagnostic> found;
    run_semantic_checks(buf, is_cpp, is_cuda, flags, edg_base_dir, check_filter, header_paths, found, res);
    /* The lines each list has had a finding on: most of what follows names one
       line, and looking through every finding for it is quadratic. */
    std::map<const std::vector<Diagnostic> *, std::unordered_set<uint32_t>> lines;
    for (Diagnostic &d : found) {
      std::vector<Diagnostic> *to = &diags;
      for (size_t i = 0; i < header_paths.size(); ++i) {
        if (d.file == header_paths[i]) to = &header_diags[i];
      }
      const auto had = lines.try_emplace(to);
      if (had.second) {
        for (const Diagnostic &o : *to) had.first->second.insert(o.line);
      }
      const bool none_on_line = had.first->second.count(d.line) == 0;
      if (none_on_line && (d.check == "google-readability-casting" || d.message == kWithdraw ||
                           (d.message == kHint && d.check != "readability-named-parameter"))) {
        /* Nothing for it to change. */
      } else if (d.check == "google-readability-casting") {
        /* The types decide which cast is named; the finding is the token check's. */
        for (Diagnostic &o : *to) {
          if (o.check == d.check && o.line == d.line && o.col == d.col) {
            o.message = d.message;
            o.typed = true;
          }
        }
      } else if (d.message == kHint && d.check == "readability-named-parameter") {
        use_parameter_names(buf, d, *to);
      } else if (d.message == kHint) {
        for (Diagnostic &o : *to) {
          if (o.check == d.check && o.line == d.line && o.col == d.col) o.hint = d.hint;
        }
      } else if (!d.hint.empty() && std::any_of(to->begin(), to->end(), [&](const Diagnostic &o) {
                   return o.check == d.check && o.line == d.line && o.col == d.col;
                 })) {
        /* The token check found it too: it takes what the types say. */
        for (Diagnostic &o : *to) {
          if (o.check == d.check && o.line == d.line && o.col == d.col) o.hint = d.hint;
        }
      } else if (d.message == kWithdraw) {
        to->erase(std::remove_if(to->begin(), to->end(),
                                 [&](const Diagnostic &o) {
                                   /* use-auto's finding is at the type before the name, and only
                                      the one about a cast is withdrawn. */
                                   if (d.check == "modernize-use-auto") {
                                     return o.check == d.check && o.line == d.line && o.col <= d.col &&
                                            o.message.find(" cast ") != std::string::npos;
                                   }
                                   return o.check == d.check && o.line == d.line && o.col == d.col;
                                 }),
                  to->end());
      } else {
        had.first->second.insert(d.line);
        to->push_back(std::move(d));
      }
    }
  }
  if (!is_cuda) check_macro_bodies(buf, is_cpp, is_cuda, flags, edg_base_dir, run_semantic, check_filter, diags);
  /* misc-header-include-cycle: it needs the order the files are read in. */
  if (check_filter.is_enabled("misc-header-include-cycle") && !is_cuda) {
    std::vector<std::string> user_dirs, sys_dirs, preincludes;
    include_dirs(flags, user_dirs, sys_dirs, preincludes);
    std::string out; /* used even if it fails: an unguarded cycle never ends */
    capture(host_preprocessor({"-E", "-dI"}, file_path, is_cpp, flags), out);
    std::map<std::string, std::vector<Diagnostic>> filtered; /* headers not in `header_bufs` */
    const auto ignored = cfg.options.find("misc-header-include-cycle.IgnoredFilesList");
    for (const IncludeCycle &c :
         find_include_cycles(out, file_path, user_dirs, sys_dirs, ignored == cfg.options.end() ? "" : ignored->second)) {
      Diagnostic d{c.path, c.line, c.col, "misc-header-include-cycle", c.message, {}, false};
      if (c.path == absolute_path(file_path)) {
        d.file = buf.path;
        diags.push_back(std::move(d));
        continue;
      }
      const auto at = std::find(header_paths.begin(), header_paths.end(), c.path);
      if (at != header_paths.end()) {
        header_diags[static_cast<size_t>(at - header_paths.begin())].push_back(std::move(d));
      } else if (c.from_main) {
        filtered[c.path].push_back(std::move(d));
      }
    }
    for (auto &[path, found] : filtered) {
      SourceBuffer hbuf;
      if (hbuf.load(path)) finish_diags(hbuf, found, opts, check_filter, werror_filter, res);
    }
  }
  /* The front end's notes of which function each name in the file is. */
  std::map<std::pair<uint32_t, uint32_t>, std::string> refs;
  /* ...and where a member of each class is first accessed. */
  std::map<std::string, std::pair<uint32_t, uint32_t>> members;
  diags.erase(std::remove_if(diags.begin(), diags.end(),
                             [&](const Diagnostic &d) {
                               if (d.check != "misc-include-cleaner") return false;
                               const std::pair<uint32_t, uint32_t> at(d.line, d.col);
                               if (d.message.compare(0, 4, "ref ") == 0) {
                                 refs.emplace(at, d.message);
                               } else if (d.message.compare(0, 4, "use ") == 0) {
                                 const auto it = members.emplace(d.message.substr(4), at).first;
                                 it->second = std::min(it->second, at);
                               } else {
                                 return false;
                               }
                               return true;
                             }),
              diags.end());
  /* misc-include-cleaner and google-upgrade-googletest-case: what each file
     declares, as the preprocessor sees it. */
  const bool cleaner = check_filter.is_enabled("misc-include-cleaner") && !is_cuda;
  bool gtest = check_filter.is_enabled("google-upgrade-googletest-case") && is_cpp && !is_cuda;
  if (gtest) {
    gtest = may_use_test_case(buf.text);
    for (const SourceBuffer &h : header_bufs) gtest = gtest || may_use_test_case(h.text);
  }
  if (cleaner || gtest) {
    std::string out;
    if (capture(host_preprocessor({"-E", "-dD", "-dI"}, file_path, is_cpp, flags), out)) {
      auto option = [&](const char *name, const char *def) {
        const auto it = cfg.options.find(std::string("misc-include-cleaner.") + name);
        return it == cfg.options.end() ? std::string(def) : it->second;
      };
      if (cleaner) {
        const size_t before = diags.size();
        std::vector<IncludeRepeat> uses;
        for (Diagnostic &d : include_cleaner(file_path, buf.text, out, option("UnusedIncludes", "true") != "false",
                                             option("MissingIncludes", "true") != "false",
                                             option("IgnoreHeaders", ""), &uses, &refs)) {
          d.file = buf.path;
          diags.push_back(std::move(d));
        }
        /* The same name for another function: another report. */
        std::set<std::pair<std::string, std::string>> named;
        for (IncludeRepeat &u : uses) {
          const auto ref = refs.find({u.ref_line, u.ref_col});
          if (ref == refs.end()) continue;
          if (named.insert({u.symbol, ref->second}).second && !u.first) {
            u.diag.file = buf.path;
            diags.push_back(std::move(u.diag));
          }
        }
        /* A member accessed earlier has used the class up, as in clang. */
        auto used_up = [&](const Diagnostic &d) {
          const size_t open = d.message.find('"'), close = d.message.rfind('"');
          if (open == std::string::npos) return false;
          const auto it = members.find(d.message.substr(open + 1, close - open - 1));
          return it != members.end() && it->second < std::make_pair(d.line, d.col);
        };
        diags.erase(std::remove_if(diags.begin() + static_cast<std::ptrdiff_t>(before), diags.end(), used_up),
                    diags.end());
      }
      if (gtest) {
        for (Diagnostic &d : upgrade_googletest_case(file_path, buf.text, out)) {
          d.file = buf.path;
          diags.push_back(std::move(d));
        }
        for (size_t i = 0; i < header_bufs.size(); ++i) {
          for (Diagnostic &d : upgrade_googletest_case(header_paths[i], header_bufs[i].text, out)) {
            header_diags[i].push_back(std::move(d));
          }
        }
      }
    }
  }
  finish_diags(buf, diags, opts, check_filter, werror_filter, res, is_cuda ? nullptr : &inactive);
  for (size_t i = 0; i < header_bufs.size(); ++i) {
    /* CheckHeaderFile: off, a header's own includes are not looked at. */
    if (!option_bool("modernize-deprecated-headers", "CheckHeaderFile", false)) {
      header_diags[i].erase(std::remove_if(header_diags[i].begin(), header_diags[i].end(),
                                           [](const Diagnostic &d) { return d.check == "modernize-deprecated-headers"; }),
                            header_diags[i].end());
    }
    header_diags[i].erase(std::remove_if(header_diags[i].begin(), header_diags[i].end(), main_file_only),
                          header_diags[i].end());
    finish_diags(header_bufs[i], header_diags[i], opts, check_filter, werror_filter, res, is_cuda ? nullptr : &inactive);
  }

  std::stable_sort(res.findings.begin(), res.findings.end(), [](const Finding &a, const Finding &b) {
    if (a.path != b.path) return a.path < b.path;
    if (a.d.line != b.d.line) return a.d.line < b.d.line;
    if (a.d.col != b.d.col) return a.d.col < b.d.col;
    return a.d.check < b.d.check;
  });
  drop_captures();
  return res;
}

std::string serialize(const FileResult &r) {
  std::string out;
  put(out, r.errors);
  put(out, r.failed);
  put(out, r.compile_error);
  put(out, r.crashed);
  put(out, r.nolint_count);
  put(out, r.line_filtered);
  put(out, r.findings.size());
  for (const auto &f : r.findings) {
    put_diag(out, f.d);
    put(out, f.path);
    put(out, f.offset);
    put(out, f.werror);
  }
  return out;
}

FileResult deserialize(const std::string &data) {
  FileResult r;
  if (data.empty()) {
    r.failed = true;
    return r;
  }
  Reader in{data};
  r.errors = in.str();
  r.failed = in.num() != 0;
  r.compile_error = in.num() != 0;
  r.crashed = in.num() != 0;
  r.nolint_count = in.num();
  r.line_filtered = in.num();
  for (size_t n = in.num(), i = 0; i < n; ++i) {
    Finding f;
    f.d = get_diag(in);
    f.path = in.str();
    f.offset = in.num();
    f.werror = in.num() != 0;
    r.findings.push_back(std::move(f));
  }
  return r;
}

/* A YAML scalar, quoted the way LLVM's writer does it. */
std::string yaml_scalar(const std::string &s) {
  bool control = false;
  for (unsigned char c : s) control |= (c < 32 && c != '\t') || c >= 127;
  if (control) {
    std::string out = "\"";
    for (unsigned char c : s) {
      if (c == '\n') out += "\\n";
      else if (c == '\r') out += "\\r";
      else if (c == '\t') out += "\\t";
      else if (c == '"' || c == '\\') out += std::string("\\") + static_cast<char>(c);
      else if (c < 32) {
        char hex[8];
        std::snprintf(hex, sizeof(hex), "\\x%02X", c);
        out += hex;
      } else {
        out += static_cast<char>(c);
      }
    }
    return out + "\"";
  }
  bool plain = !s.empty() && s.front() != ' ' && s.back() != ' ' && s != "null" && s != "true" && s != "false" &&
               std::strchr("-?:\\,[]{}#&*!|>'\"%@`", s.front()) == nullptr &&
               s.find_first_not_of("0123456789.+-") != std::string::npos;
  for (unsigned char c : s) plain &= std::isalnum(c) || std::strchr("_-^., \t", c) != nullptr;
  if (plain) return s;
  std::string out = "'";
  for (char c : s) out += c == '\'' ? std::string("''") : std::string(1, c);
  return out + "'";
}

std::string export_yaml(const std::string &main_file, const std::vector<Finding> &findings,
                        const std::string &build_dir) {
  std::ostringstream y;
  y << "---\nMainSourceFile:  " << yaml_scalar(main_file) << "\nDiagnostics:\n";
  for (const auto &f : findings) {
    y << "  - DiagnosticName:  " << f.d.check << "\n    DiagnosticMessage:\n"
      << "      Message:         " << yaml_scalar(f.d.message) << "\n"
      << "      FilePath:        " << yaml_scalar(f.path) << "\n"
      << "      FileOffset:      " << f.offset << "\n";
    if (f.d.fixes.empty()) {
      y << "      Replacements:    []\n";
    } else {
      y << "      Replacements:\n";
      for (const auto &fix : f.d.fixes) {
        y << "        - FilePath:        " << yaml_scalar(fix.file.empty() ? f.path : fix.file) << "\n"
          << "          Offset:          " << fix.offset << "\n"
          << "          Length:          " << fix.length << "\n"
          << "          ReplacementText: " << yaml_scalar(fix.replacement) << "\n";
      }
    }
    y << "    Level:           " << (f.d.is_error ? "Error" : "Warning") << "\n"
      << "    BuildDirectory:  " << yaml_scalar(build_dir) << "\n";
  }
  y << "...\n";
  return y.str();
}

void print_finding(const Finding &f, bool color) {
  const std::string tag = " [" + f.d.check + (f.werror ? ",-warnings-as-errors" : "") + "]";
  const char *level = f.d.is_error ? "error: " : "warning: ";
  if (!color) {
    std::cout << f.d.file << ":" << f.d.line << ":" << f.d.col << ": " << level << f.d.message << tag << "\n";
    return;
  }
  std::cout << "\033[1m" << f.d.file << ":" << f.d.line << ":" << f.d.col << ": \033[0m\033[0;1;"
            << (f.d.is_error ? "31m" : "35m") << level << "\033[0m\033[1m" << f.d.message << tag << "\033[0m\n";
}

/* Writes the fixes of `findings` to their files, formatting the changed text. */
void apply_all_fixes(const std::vector<Finding> &findings, const std::string &style) {
  std::map<std::string, std::vector<FixIt>> per_file;
  /* The edits of one diagnostic are applied together or not at all: half of a
     pair of braces does not compile. */
  std::map<std::string, std::map<size_t, size_t>> taken; /* replaced ranges, begin to end */
  std::set<std::pair<std::string, std::string>> includes;
  size_t total = 0, applied = 0;
  for (const auto &f : findings) {
    const auto target = [&](const FixIt &fix) -> const std::string & { return fix.file.empty() ? f.path : fix.file; };
    const bool clash = std::any_of(f.d.fixes.begin(), f.d.fixes.end(), [&](const FixIt &fix) {
      auto &ranges = taken[target(fix)];
      auto it = ranges.lower_bound(fix.offset + std::max<size_t>(fix.length, 1));
      if (fix.length == 0) it = ranges.lower_bound(fix.offset);
      return it != ranges.begin() && std::prev(it)->second > fix.offset;
    });
    if (clash) continue;
    bool any = false;
    for (const auto &fix : f.d.fixes) {
      /* One `#include` serves every diagnostic that asks for it. */
      if (fix.length == 0 && fix.replacement.compare(0, 8, "#include") == 0 &&
          !includes.insert({target(fix), fix.replacement}).second) {
        continue;
      }
      if (fix.length > 0) taken[target(fix)][fix.offset] = fix.offset + fix.length;
      per_file[target(fix)].push_back(fix);
      any = true;
    }
    total += any;
  }
  for (auto &entry : per_file) {
    SourceBuffer buf;
    if (!buf.load(entry.first)) continue;
    std::vector<FixIt> fixes = entry.second;
    std::stable_sort(fixes.begin(), fixes.end(), [](const FixIt &a, const FixIt &b) { return a.offset < b.offset; });
    std::string fixed = buf.text;
    const size_t n = apply_fixes(fixed, fixes);
    if (n == 0) continue;
    std::ofstream wf(entry.first, std::ios::binary | std::ios::trunc);
    if (!wf) continue;
    wf.write(fixed.data(), static_cast<std::streamsize>(fixed.size()));
    wf.close();
    applied += n;
    if (style.empty() || style == "none") continue;
    std::vector<std::string> args = {"clang-format", "-i", "--style=" + style};
    long shift = 0;
    size_t last_end = 0;
    for (const auto &fix : fixes) {
      if (fix.offset < last_end || fix.offset + fix.length > buf.text.size()) continue;
      last_end = fix.offset + fix.length;
      args.push_back("--offset=" + std::to_string(static_cast<long>(fix.offset) + shift));
      args.push_back("--length=" + std::to_string(fix.replacement.size()));
      shift += static_cast<long>(fix.replacement.size()) - static_cast<long>(fix.length);
    }
    args.push_back(entry.first);
    std::string out;
    if (!finish(start(args), out)) std::cerr << "edg-tidy: warning: clang-format failed; fixes left unformatted\n";
  }
  if (total > 0) {
    size_t edits = 0;
    for (const auto &e : per_file) edits += e.second.size();
    std::cerr << "edg-tidy applied " << applied << " of " << edits << " suggested fixes.\n";
  }
}

int dump_config(const CliOptions &opts) {
  ClangTidyConfig cfg;
  std::string error;
  if (!effective_config(opts.files.empty() ? "." : opts.files[0], opts, cfg, error)) {
    std::cerr << error;
    return 1;
  }
  const CheckFilter filter = make_filter(cfg.checks, opts.checks_arg);
  auto join = [](const std::string &a, const std::string &b) {
    return a.empty() ? b : b.empty() ? a : a + "," + b;
  };
  auto quoted = [](const std::string &s) {
    const std::string y = yaml_scalar(s);
    return y.empty() || y == s ? "'" + s + "'" : y;
  };
  std::cout << "---\n"
            << "Checks:          " << quoted(join(cfg.checks, opts.checks_arg)) << "\n"
            << "WarningsAsErrors: " << quoted(join(cfg.warnings_as_errors, opts.werror_arg)) << "\n"
            << "HeaderFilterRegex: " << quoted(cfg.header_filter.value_or(".*")) << "\n"
            << "ExcludeHeaderFilterRegex: " << quoted(cfg.exclude_header_filter.value_or("")) << "\n"
            << "FormatStyle:     " << yaml_scalar(cfg.format_style.value_or("none")) << "\n";
  if (cfg.user) std::cout << "User:            " << yaml_scalar(*cfg.user) << "\n";
  CheckOptionMap shown;
  for (const auto &k : known_options()) {
    /* The naming styles have no defaults: only those set are shown. */
    if (std::string(k.check) == "readability-identifier-naming") continue;
    if (filter.is_enabled(k.check)) shown[std::string(k.check) + "." + k.name] = k.def;
  }
  for (const auto &o : cfg.options) shown[o.first] = o.second;
  if (!shown.empty()) {
    std::cout << "CheckOptions:\n";
    for (const auto &o : shown) std::cout << "  " << o.first << ": " << yaml_scalar(o.second) << "\n";
  }
  auto list = [](const char *key, const std::vector<std::string> &v) {
    if (v.empty()) return;
    std::cout << key << ":\n";
    for (const auto &s : v) std::cout << "  - " << yaml_scalar(s) << "\n";
  };
  list("ExtraArgs", cfg.extra_args);
  list("ExtraArgsBefore", cfg.extra_args_before);
  list("RemovedArgs", cfg.removed_args);
  std::cout << "SystemHeaders:   " << (cfg.system_headers.value_or(false) ? "true" : "false") << "\n";
  if (cfg.use_color) std::cout << "UseColor:        " << (*cfg.use_color ? "true" : "false") << "\n";
  std::cout << "...\n";
  return 0;
}

/* True if a glob of `globs` turns `check` on, under its name or an alias. */
bool globs_enable(const std::string &globs, const std::string &check) {
  CheckFilter f;
  f.add_rules(globs);
  return f.is_enabled(check, false);
}

int explain_config(const CliOptions &opts) {
  ClangTidyConfig cfg;
  std::string error;
  if (!effective_config(opts.files.empty() ? "." : opts.files[0], opts, cfg, error)) {
    std::cerr << error;
    return 1;
  }
  for (const std::string &check : enabled_checks(make_filter(cfg.checks, opts.checks_arg))) {
    std::string where = "clang-tidy binary";
    if (globs_enable(opts.checks_arg, check)) {
      where = "command-line option '-checks'";
    } else {
      for (size_t i = cfg.check_sources.size(); i-- > 0;) {
        if (globs_enable(cfg.check_sources[i].second, check)) {
          where = cfg.check_sources[i].first;
          break;
        }
      }
    }
    std::cout << "'" << check << "' is enabled in the " << where << ".\n";
  }
  return 0;
}

int verify_config(const CliOptions &opts) {
  ClangTidyConfig cfg;
  std::string error;
  if (!effective_config(opts.files.empty() ? "." : opts.files[0], opts, cfg, error)) {
    std::cerr << error;
    return 1;
  }
  bool bad = false;
  auto known_check = [](const std::string &glob) {
    for (const auto &ci : all_checks()) {
      if (glob_match(glob, ci.name)) return true;
    }
    return false;
  };
  auto sources = cfg.check_sources;
  sources.emplace_back("command-line option '-checks'", opts.checks_arg);
  for (const auto &src : sources) {
    std::istringstream globs(src.second);
    for (std::string g; std::getline(globs, g, ',');) {
      const size_t a = g.find_first_not_of(" \t\r\n");
      if (a == std::string::npos) continue;
      g = g.substr(a, g.find_last_not_of(" \t\r\n") - a + 1);
      if (g[0] == '-' || g.rfind("clang-diagnostic", 0) == 0 || known_check(g)) continue;
      std::cerr << src.first << ": warning: unknown check '" << g << "'\n";
      bad = true;
    }
  }
  for (const auto &o : cfg.options) {
    const size_t dot = o.first.find('.');
    if (dot == std::string::npos) continue; /* a global option */
    const std::string check = o.first.substr(0, dot), name = o.first.substr(dot + 1);
    const CheckInfo *info = nullptr;
    for (const auto &ci : all_checks()) {
      if (check == ci.name) info = &ci;
    }
    if (info == nullptr) {
      std::cerr << "warning: unknown check '" << check << "' in option '" << o.first << "'\n";
      bad = true;
      continue;
    }
    const std::string canonical = info->alias_of ? info->alias_of : check;
    bool honoured = false;
    for (const auto &k : known_options()) honoured |= canonical == k.check && name == k.name;
    if (!honoured) std::cerr << "warning: option '" << o.first << "' is not honoured by edg-tidy\n";
  }
  if (bad) return 1;
  std::cout << "No config errors detected.\n";
  return 0;
}

bool parse_line_filter(const std::string &json, std::vector<LineFilterEntry> &out) {
  yaml::Node root;
  if (!yaml::parse(json, root) || root.kind != yaml::Node::Seq) return false;
  for (const auto &item : root.items) {
    const yaml::Node *name = item.get("name");
    if (name == nullptr) return false;
    LineFilterEntry e;
    e.name = name->value;
    if (const yaml::Node *lines = item.get("lines")) {
      for (const auto &r : lines->items) {
        if (r.items.size() != 2) return false;
        e.lines.emplace_back(std::atol(r.items[0].value.c_str()), std::atol(r.items[1].value.c_str()));
      }
    }
    out.push_back(std::move(e));
  }
  return true;
}

/* Replaces each @file argument with the arguments in the file. */
std::vector<std::string> expand_args(int argc, char **argv) {
  std::vector<std::string> out;
  for (int i = 1; i < argc; ++i) {
    std::ifstream in(argv[i][0] == '@' ? argv[i] + 1 : "");
    if (argv[i][0] != '@' || !in) {
      out.push_back(argv[i]);
      continue;
    }
    std::string word;
    char quote = 0, c = 0;
    bool has = false;
    while (in.get(c)) {
      if (quote) {
        if (c == quote) quote = 0;
        else word += c;
      } else if (c == '"' || c == '\'') {
        quote = c;
        has = true;
      } else if (c == '\\' && in.get(c)) {
        word += c;
        has = true;
      } else if (std::isspace(static_cast<unsigned char>(c))) {
        if (has) out.push_back(word);
        word.clear();
        has = false;
      } else {
        word += c;
        has = true;
      }
    }
    if (has) out.push_back(word);
  }
  return out;
}

/* 0 to go on, otherwise the exit status plus one. */
int parse_args(const std::vector<std::string> &args, CliOptions &opts) {
  auto fail = [](const std::string &msg) {
    std::cerr << "edg-tidy: " << msg << "\n";
    return 2;
  };
  auto append = [](std::string &list, const std::string &v) { list += (list.empty() ? "" : ",") + v; };
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    if (opts.has_double_dash) {
      opts.extra_compiler_args.push_back(a);
      continue;
    }
    if (a == "--") {
      opts.has_double_dash = true;
      continue;
    }
    if (a.size() < 2 || a[0] != '-') {
      opts.files.push_back(a);
      continue;
    }
    if (a.compare(0, 2, "-j") == 0 && a.size() > 2 && std::isdigit(static_cast<unsigned char>(a[2]))) {
      opts.jobs = std::max(1, std::atoi(a.c_str() + 2));
      continue;
    }
    std::string name = a.substr(a[1] == '-' ? 2 : 1), value;
    const size_t eq = name.find('=');
    const bool has_eq = eq != std::string::npos;
    if (has_eq) {
      value = name.substr(eq + 1);
      name.resize(eq);
    }
    auto flag = [&](bool &out) { out = !has_eq || value == "true" || value == "1"; };
    if (name == "h" || name == "help") {
      print_usage(std::cout);
      return 1;
    }
    if (name == "version") {
      std::cout << "edg-tidy (clang-tidy work-alike on the EDG front end)\n";
      return 1;
    }
    bool b = false;
    if (name == "list-checks") flag(opts.list_checks);
    else if (name == "dump-config") flag(opts.dump_config);
    else if (name == "explain-config") flag(opts.explain_config);
    else if (name == "verify-config") flag(opts.verify_config);
    else if (name == "allow-no-checks") flag(opts.allow_no_checks);
    else if (name == "fix") flag(opts.fix);
    else if (name == "fix-errors") { flag(opts.fix_errors); opts.fix |= opts.fix_errors; }
    else if (name == "fix-notes") { flag(b); opts.fix |= b; }
    else if (name == "quiet") flag(opts.quiet);
    else if (name == "use-color") { flag(b); opts.use_color = b; }
    else if (name == "system-headers") { flag(b); opts.system_headers = b; }
    else if (name == "semantic") { opts.force_semantic = true; opts.force_fast = false; }
    else if (name == "fast") { opts.force_fast = true; opts.force_semantic = false; }
    else {
      static const char *const kValued[] = {"checks", "warnings-as-errors", "config", "config-file", "p", "j",
                                            "header-filter", "exclude-header-filter", "line-filter",
                                            "export-fixes", "extra-arg", "extra-arg-before", "removed-arg",
                                            "format-style"};
      bool known = false;
      for (const char *k : kValued) known |= name == k;
      if (!known) return fail("unknown option: " + a);
      if (!has_eq) {
        if (i + 1 >= args.size()) return fail("option " + a + " needs a value");
        value = args[++i];
      }
      if (name == "checks") append(opts.checks_arg, value);
      else if (name == "warnings-as-errors") append(opts.werror_arg, value);
      else if (name == "config") { if (!value.empty()) opts.config_text = value; }
      else if (name == "config-file") opts.config_file = value;
      else if (name == "p") opts.build_path = value;
      else if (name == "j") opts.jobs = std::max(1, std::atoi(value.c_str()));
      else if (name == "header-filter") opts.header_filter = value;
      else if (name == "exclude-header-filter") opts.exclude_header_filter = value;
      else if (name == "export-fixes") opts.export_fixes = value;
      else if (name == "extra-arg") opts.extra_args.push_back(value);
      else if (name == "extra-arg-before") opts.extra_args_before.push_back(value);
      else if (name == "removed-arg") opts.removed_args.push_back(value);
      else if (name == "format-style") opts.format_style = value;
      else if (!parse_line_filter(value, opts.line_filter)) return fail("invalid --line-filter: " + value);
    }
  }
  if (opts.config_text && opts.config_file) {
    std::cerr << "Error: --config-file and --config are mutually exclusive. Specify only one.\n";
    return 2;
  }
  return 0;
}

/* compile_commands.json in a directory above `file`, as clang-tidy looks for it. */
std::string find_database(const std::string &file) {
  std::string dir = absolute_path(file);
  while (dir.size() > 1) {
    dir.resize(dir.find_last_of('/'));
    const std::string candidate = dir + "/compile_commands.json";
    if (access(candidate.c_str(), R_OK) == 0) return candidate;
  }
  return {};
}

}  // namespace

/* The front end builds hundreds of megabytes of tables, and faulting them in
   4 KiB at a time is a good part of the run.  Where transparent huge pages are
   given only on request (`madvise`), glibc asks for them when told to, and it
   reads that only at startup: so start again, once, with the tunable set.  A
   GLIBC_TUNABLES of the user's own stands. */
void use_huge_pages(char **argv) {
  if (std::getenv("EDG_TIDY_HUGE_PAGES") != nullptr) {
    /* The second start: glibc has read it, and the compilers run from here need not. */
    unsetenv("EDG_TIDY_HUGE_PAGES");
    unsetenv("GLIBC_TUNABLES");
    return;
  }
  if (std::getenv("GLIBC_TUNABLES") != nullptr) return;
  std::ifstream thp("/sys/kernel/mm/transparent_hugepage/enabled");
  std::string modes;
  if (!std::getline(thp, modes) || modes.find("[madvise]") == std::string::npos) return;
  /* By its path, so that the process keeps its name. */
  char self[4096];
  const ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
  if (length <= 0) return;
  self[length] = '\0';
  setenv("GLIBC_TUNABLES", "glibc.malloc.hugetlb=1", 1);
  setenv("EDG_TIDY_HUGE_PAGES", "1", 1);
  execv(self, argv);
  /* Not started again: go on as we are. */
  unsetenv("EDG_TIDY_HUGE_PAGES");
  unsetenv("GLIBC_TUNABLES");
}

int main(int argc, char **argv) {
  CliOptions opts;
  if (const int status = parse_args(expand_args(argc, argv), opts)) return status - 1;

  if (opts.dump_config) return dump_config(opts);
  if (opts.verify_config) return verify_config(opts);
  if (opts.explain_config) return explain_config(opts);
  use_huge_pages(argv);

  ClangTidyConfig cfg;
  std::string config_error;
  if (!effective_config(opts.files.empty() ? "." : opts.files[0], opts, cfg, config_error)) {
    std::cerr << config_error;
    return 1;
  }
  const std::vector<std::string> enabled = enabled_checks(make_filter(cfg.checks, opts.checks_arg));

  if (opts.list_checks) {
    if (enabled.empty() && !opts.allow_no_checks) {
      std::cerr << "No checks enabled.\n";
      return 1;
    }
    std::cout << "Enabled checks:\n";
    for (const auto &name : enabled) std::cout << "    " << name << "\n";
    std::cout << "\n";
    return 0;
  }

  if (enabled.empty() && !opts.allow_no_checks) {
    std::cerr << "Error: no checks enabled.\n";
    print_usage();
    return 1;
  }
  if (opts.files.empty()) {
    std::cerr << "Error: no input files specified.\n";
    print_usage();
    return 1;
  }

  CompileDatabase cdb;
  if (!opts.build_path.empty()) {
    if (!cdb.load_from_path(opts.build_path)) {
      std::cerr << "edg-tidy: warning: could not load compile_commands.json from '"
                << opts.build_path << "'\n";
    }
  } else if (!opts.has_double_dash) {
    const std::string found = find_database(opts.files[0]);
    if (!found.empty()) cdb.load_from_path(found);
  }

  std::string edg_base_dir = find_edg_base_dir();
  std::vector<FileResult> results(opts.files.size());

  if (opts.jobs <= 1 || opts.files.size() <= 1) {
    for (size_t i = 0; i < opts.files.size(); ++i) {
      results[i] = process_single_file(opts.files[i], opts, cdb, edg_base_dir);
    }
  } else {
    /* Pre-warm host toolchain discovery once before fork() if semantic mode may run. */
    if (!opts.force_fast && (opts.force_semantic || cdb.loaded() || opts.has_double_dash)) {
      warmup_host_toolchain();
    }

    /* Parallel execution using fork() workers (EDG's global state is per-process). */
    const size_t max_workers = std::min<size_t>(opts.jobs, opts.files.size());
    struct Worker {
      pid_t pid = -1;
      int read_fd = -1;
      size_t file_idx = 0;
    };
    std::vector<Worker> active;
    size_t next_idx = 0;

    auto collect_one = [&](size_t slot) {
      Worker w = active[slot];
      active.erase(active.begin() + static_cast<std::ptrdiff_t>(slot));
      const std::string data = drain(w.read_fd);
      close(w.read_fd);
      int status = 0;
      waitpid(w.pid, &status, 0);
      results[w.file_idx] = deserialize(data);
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        results[w.file_idx].failed = true;
        results[w.file_idx].errors += "edg-tidy: error: the worker " + how_it_died(status) + " while analyzing " +
                                      absolute_path(opts.files[w.file_idx]) + "; its findings are missing.\n";
      }
    };

    while (next_idx < opts.files.size() || !active.empty()) {
      while (active.size() < max_workers && next_idx < opts.files.size()) {
        int pipefd[2];
        if (pipe(pipefd) != 0) {
          /* Fallback to in-process on pipe failure */
          results[next_idx] = process_single_file(opts.files[next_idx], opts, cdb, edg_base_dir);
          ++next_idx;
          continue;
        }
        std::cout.flush();
        std::cerr.flush();
        pid_t pid = fork();
        if (pid == 0) {
          close(pipefd[0]);
          const std::string data = serialize(process_single_file(opts.files[next_idx], opts, cdb, edg_base_dir));
          write_all(pipefd[1], data);
          close(pipefd[1]);
          _exit(0);
        } else if (pid > 0) {
          close(pipefd[1]);
          active.push_back(Worker{pid, pipefd[0], next_idx});
          ++next_idx;
        } else {
          close(pipefd[0]);
          close(pipefd[1]);
          results[next_idx] = process_single_file(opts.files[next_idx], opts, cdb, edg_base_dir);
          ++next_idx;
        }
      }
      if (!active.empty()) {
        collect_one(0);
      }
    }
  }

  /* A header seen from several files is reported once. */
  std::vector<Finding> all;
  std::set<std::tuple<std::string, uint32_t, uint32_t, std::string, std::string>> seen;
  bool failed = false, compile_error = false, crashed = false;
  size_t nolint_count = 0, line_filtered = 0, werrors = 0;
  const bool color = cfg.use_color.value_or(isatty(1) != 0);
  for (size_t i = 0; i < results.size(); ++i) {
    FileResult &r = results[i];
    std::cout.flush();
    std::cerr << r.errors;
    failed |= r.failed;
    compile_error |= r.compile_error;
    crashed |= r.crashed;
    nolint_count += r.nolint_count;
    line_filtered += r.line_filtered;
    if (r.compile_error) std::cerr << "Error while processing " << absolute_path(opts.files[i]) << ".\n";
    for (Finding &f : r.findings) {
      if (!seen.insert({f.path, f.d.line, f.d.col, f.d.check, f.d.message}).second) continue;
      print_finding(f, color);
      werrors += f.werror;
      all.push_back(std::move(f));
    }
  }
  std::cout.flush();

  if (!opts.export_fixes.empty() && !all.empty()) {
    char cwd[PATH_MAX];
    std::string dir = getcwd(cwd, sizeof(cwd)) ? cwd : ".";
    const CompileCommand cc = cdb.loaded() ? cdb.lookup(opts.files[0]) : CompileCommand();
    if (cc.found) dir = cc.directory;
    std::ofstream out(opts.export_fixes, std::ios::binary | std::ios::trunc);
    out << export_yaml(absolute_path(opts.files[0]), all, dir);
    if (!out) {
      std::cerr << "Error opening output file: " << opts.export_fixes << "\n";
      failed = true;
    }
  }

  if (compile_error) std::cerr << "Found compiler error(s).\n";
  if (opts.fix) {
    if (crashed && !opts.fix_errors) {
      std::cerr << "The front end crashed, but -fix-errors was not specified.\nFixes have NOT been applied.\n";
    } else if (compile_error && !opts.fix_errors) {
      std::cerr << "Found compiler errors, but -fix-errors was not specified.\nFixes have NOT been applied.\n";
    } else {
      apply_all_fixes(all, cfg.format_style.value_or("none"));
    }
  }
  if (!opts.quiet) {
    if (nolint_count + line_filtered > 0) {
      std::cerr << "Suppressed " << nolint_count + line_filtered << " warnings (";
      if (line_filtered) std::cerr << line_filtered << " due to line filter" << (nolint_count ? ", " : "");
      if (nolint_count) std::cerr << nolint_count << " NOLINT";
      std::cerr << ").\n";
    }
    if (werrors) std::cerr << werrors << (werrors == 1 ? " warning treated as error\n" : " warnings treated as errors\n");
  }
  return failed ? 1 : 0;
}
