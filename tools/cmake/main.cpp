// build/nfcmake, "nfcxx cmake": the cmake command line on nfcast-cmake (lib/ast/cmake, docs/notes/nfcast-cmake.md).
//   nfcmake [-S src] [-B build] [-D var[:type]=value] ... | <path>    configure and generate (Ninja only)
//   nfcmake --build <dir>     nfcmake --install <dir>     nfcmake -E <command>     nfcmake -P <script>
// What it does not do is refused, not ignored.
#include <algorithm>
#include <cctype>
#include <fnmatch.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utime.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "nfcast_cmake.hpp"
#include "nfcast_cmake_impl.hpp"
#include "presets.hpp"

namespace fs = std::filesystem;
using nfcast::cmake::State;
using Args = std::vector<std::string>;

namespace {

std::string g_self;  // this program: CMAKE_COMMAND, and what build.ninja runs to configure again
std::string ctest_path() { return g_self.substr(0, g_self.rfind('/') + 1) + "nfctest"; }  // build.ninja links it

struct Error {
  std::string message;
};
[[noreturn]] void fail(const std::string& m) { throw Error{m}; }

bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

std::string absolute(const std::string& p) {
  std::string r = fs::absolute(p).lexically_normal().string();
  while (r.size() > 1 && r.back() == '/') r.pop_back();
  return r;
}

bool slurp(const std::string& path, std::string& out) {
  std::error_code ec;
  if (fs::is_directory(path, ec)) return false;
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

// Runs a program and waits for it. WD: its working directory ("": this one's).
int run(const Args& argv, const std::string& wd = std::string()) {
  std::fflush(stdout);
  std::fflush(stderr);
  const pid_t pid = fork();
  if (pid < 0) fail(std::string("fork: ") + std::strerror(errno));
  if (pid == 0) {
    if (!wd.empty() && chdir(wd.c_str()) != 0) {
      std::perror(wd.c_str());
      _exit(1);
    }
    std::vector<char*> v;
    for (const std::string& a : argv) v.push_back(const_cast<char*>(a.c_str()));
    v.push_back(nullptr);
    execvp(v[0], v.data());
    std::perror(v[0]);
    _exit(127);
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0)
    if (errno != EINTR) fail(std::string("waitpid: ") + std::strerror(errno));
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

// ---- -E --------------------------------------------------------------------------------------------------------------
void copy_one(const fs::path& from, const fs::path& to, bool if_different) {
  std::string a, b;
  if (if_different && slurp(from.string(), a) && slurp(to.string(), b) && a == b) return;
  fs::copy_file(from, to, fs::copy_options::overwrite_existing);
}

void copy_tree(const fs::path& from, const fs::path& to, bool if_different) {
  fs::create_directories(to);
  for (const fs::directory_entry& e : fs::directory_iterator(from)) {
    const fs::path into = to / e.path().filename();
    if (e.is_directory()) copy_tree(e.path(), into, if_different);
    else copy_one(e.path(), into, if_different);
  }
}

// -E tar <[cxt][vfzjJ]...> <archive> [options] [files]: the host's tar, and unzip for a zip archive (cmake's reads both,
// and finds the compression itself)
int tar_mode(const Args& a) {
  if (a.size() < 2) fail("-E tar needs a mode and an archive");
  std::string mode = a[0];
  const std::string archive = a[1];
  const bool extract = mode.find('x') != std::string::npos, list = mode.find('t') != std::string::npos;
  bool zip = false, touch = false;
  Args more;
  for (std::size_t k = 2; k < a.size(); ++k) {
    if (a[k] == "--touch") touch = true;
    else if (a[k] == "--format=gnutar") more.push_back("--format=gnu");
    else if (a[k] == "--format=zip") zip = true;
    else if (starts(a[k], "--format=") && a[k] != "--format=pax" && a[k] != "--format=paxr") fail("-E tar does not support " + a[k]);
    else more.push_back(a[k]);
  }
  if (extract || list) {
    char magic[2] = {0, 0};
    std::ifstream(archive, std::ios::binary).read(magic, 2);
    zip = magic[0] == 'P' && magic[1] == 'K';
    // tar finds the compression itself when reading
    for (const char c : {'z', 'j', 'J'})
      for (std::size_t p; (p = mode.find(c)) != std::string::npos;) mode.erase(p, 1);
  }
  if (zip) {
    if (!extract && !list) fail("-E tar does not create zip archives");
    Args v{"unzip", list ? "-l" : "-o"};
    if (extract && mode.find('v') == std::string::npos) v.push_back("-q");
    if (extract && touch) v.push_back("-DD");  // the files get the time of extraction
    v.push_back(archive);
    v.insert(v.end(), more.begin(), more.end());
    return run(v);
  }
  Args v{"tar", mode, archive};
  if (touch) v.push_back("-m");
  v.insert(v.end(), more.begin(), more.end());
  return run(v);
}

int command_mode(const Args& a) {
  if (a.empty()) fail("-E needs a command");
  const std::string& cmd = a[0];
  const Args rest(a.begin() + 1, a.end());
  auto need = [&](std::size_t n) {
    if (rest.size() < n) fail("-E " + cmd + " needs more arguments");
  };
  if (cmd == "echo" || cmd == "echo_append") {
    for (std::size_t k = 0; k < rest.size(); ++k) std::printf("%s%s", k ? " " : "", rest[k].c_str());
    if (cmd == "echo") std::printf("\n");
  } else if (cmd == "true") {
  } else if (cmd == "false") {
    return 1;
  } else if (cmd == "make_directory") {
    for (const std::string& p : rest) fs::create_directories(p);
  } else if (cmd == "copy" || cmd == "copy_if_different") {
    need(2);
    const fs::path to = rest.back();
    const bool into = fs::is_directory(to);
    if (rest.size() > 2 && !into) fail("Error: Target (for copy command) \"" + rest.back() + "\" is not a directory.");
    for (std::size_t k = 0; k + 1 < rest.size(); ++k)
      copy_one(rest[k], into ? to / fs::path(rest[k]).filename() : to, cmd == "copy_if_different");
  } else if (cmd == "copy_directory" || cmd == "copy_directory_if_different") {
    need(2);
    for (std::size_t k = 0; k + 1 < rest.size(); ++k) copy_tree(rest[k], rest.back(), cmd != "copy_directory");
  } else if (cmd == "rm" || cmd == "remove" || cmd == "remove_directory") {
    bool force = cmd != "rm", recurse = cmd == "remove_directory", options = cmd != "remove_directory";
    int status = 0;
    for (const std::string& p : rest) {
      if (options && p == "--") { options = false; continue; }
      if (options && p.size() > 1 && p[0] == '-') {
        if (p.find('f') != std::string::npos) force = true;
        if (cmd == "rm" && p.find_first_of("rR") != std::string::npos) recurse = true;
        continue;
      }
      std::error_code ec;
      const fs::file_status st = fs::symlink_status(p, ec);
      if (!fs::exists(st)) {
        if (!force) status = 1, std::fprintf(stderr, "%s: no such file or directory\n", p.c_str());
      } else if (fs::is_directory(st)) {
        if (recurse) fs::remove_all(p);
        else status = 1, std::fprintf(stderr, "%s: is a directory\n", p.c_str());
      } else {
        fs::remove(p);
      }
    }
    return status;
  } else if (cmd == "rename") {
    need(2);
    fs::rename(rest[0], rest[1]);
  } else if (cmd == "touch" || cmd == "touch_nocreate") {
    for (const std::string& p : rest) {
      if (utime(p.c_str(), nullptr) == 0) continue;
      if (errno == ENOENT && cmd == "touch_nocreate") continue;
      if (errno != ENOENT || !std::ofstream(p, std::ios::app)) fail("cannot touch " + p);
    }
  } else if (cmd == "create_symlink" || cmd == "create_hardlink") {
    need(2);
    std::error_code ec;
    fs::remove(rest[1], ec);
    if (cmd == "create_symlink") fs::create_symlink(rest[0], rest[1]);
    else fs::create_hard_link(rest[0], rest[1]);
  } else if (cmd == "cat") {
    for (const std::string& p : rest) {
      std::string s;
      if (!slurp(p, s)) fail("cannot read " + p);
      std::fwrite(s.data(), 1, s.size(), stdout);
    }
  } else if (cmd == "compare_files") {
    const bool eol = !rest.empty() && rest[0] == "--ignore-eol";
    need(eol ? 3 : 2);
    std::string x, y;
    if (!slurp(rest[eol ? 1 : 0], x) || !slurp(rest[eol ? 2 : 1], y)) return 2;
    if (eol)
      for (std::string* s : {&x, &y}) {
        std::size_t p;
        while ((p = s->find("\r\n")) != std::string::npos) s->erase(p, 1);
      }
    return x == y ? 0 : 1;
  } else if (cmd == "chdir") {
    need(2);
    return run(Args(rest.begin() + 1, rest.end()), rest[0]);
  } else if (cmd == "env") {
    std::size_t k = 0;
    for (; k < rest.size(); ++k) {
      if (starts(rest[k], "--unset=")) unsetenv(rest[k].substr(8).c_str());
      else if (rest[k] == "--") { ++k; break; }
      else if (starts(rest[k], "--")) fail("-E env does not support " + rest[k]);
      else if (const std::size_t eq = rest[k].find('='); eq != std::string::npos && eq > 0)
        setenv(rest[k].substr(0, eq).c_str(), rest[k].c_str() + eq + 1, 1);
      else break;
    }
    if (k == rest.size()) fail("-E env needs a command");
    return run(Args(rest.begin() + static_cast<long>(k), rest.end()));
  } else if (cmd == "sleep") {
    double s = 0;
    for (const std::string& v : rest) s += std::atof(v.c_str());
    std::this_thread::sleep_for(std::chrono::duration<double>(s));
  } else if (cmd == "time") {
    need(1);
    const auto t0 = std::chrono::steady_clock::now();
    const int status = run(rest);
    std::printf("Elapsed time: %g s. (time), 0 s. (clock)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    return status;
  } else if (cmd == "md5sum" || cmd == "sha1sum" || cmd == "sha224sum" || cmd == "sha256sum" || cmd == "sha384sum" || cmd == "sha512sum") {
    // the host's tool of the same name (no hashing code of our own)
    Args v{cmd};
    v.insert(v.end(), rest.begin(), rest.end());
    return run(v);
  } else if (cmd == "tar") {
    return tar_mode(rest);
  } else {
    fail("-E does not support \"" + cmd + "\"");
  }
  return 0;
}

// ---- the cache -------------------------------------------------------------------------------------------------------
struct Entry {
  std::string name, type, value, doc;
};

// CMakeCache.txt, as CMake writes it: "//doc" lines, then NAME:TYPE=VALUE (the name quoted when it has ':', the value
// in '...' when it has spaces at an end).
std::vector<Entry> read_cache(const std::string& path) {
  std::vector<Entry> out;
  std::ifstream f(path, std::ios::binary);
  std::string line, doc;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') { doc.clear(); continue; }
    if (starts(line, "//")) { doc += line.substr(2); continue; }
    Entry e;
    std::size_t colon;
    if (line[0] == '"') {
      const std::size_t q = line.find('"', 1);
      if (q == std::string::npos) continue;
      e.name = line.substr(1, q - 1);
      colon = q + 1;
    } else {
      colon = line.find(':');
      if (colon == std::string::npos) continue;
      e.name = line.substr(0, colon);
    }
    const std::size_t eq = line.find('=', colon);
    if (eq == std::string::npos) continue;
    e.type = line.substr(colon + 1, eq - colon - 1);
    e.value = line.substr(eq + 1);
    if (e.value.size() >= 2 && e.value.front() == '\'' && e.value.back() == '\'') e.value = e.value.substr(1, e.value.size() - 2);
    e.doc = doc;
    doc.clear();
    out.push_back(std::move(e));
  }
  return out;
}

std::string cached(const std::vector<Entry>& cache, const std::string& name) {
  for (const Entry& e : cache)
    if (e.name == name) return e.value;
  return std::string();
}

void write_cache(State& S, const std::string& bin, const std::string& src) {
  auto& cache = S.impl()->cache;
  auto internal = [&](const char* n, const std::string& v) { S.set_cache(n, v, "INTERNAL"); };
  internal("CMAKE_HOME_DIRECTORY", src);
  internal("CMAKE_CACHEFILE_DIR", bin);
  internal("CMAKE_COMMAND", g_self);
  internal("CMAKE_GENERATOR", "Ninja");
  std::string text = "# This is the CMakeCache file, written by nfcast-cmake (nfcxx cmake).\n\n";
  for (const auto& [name, e] : cache) {
    if (name == "__ASM_ENABLED" || e.value.find('\n') != std::string::npos) continue;  // set again by every configure
    const auto advanced = e.props.find("ADVANCED");
    if (advanced != e.props.end() && State::is_true(advanced->second) && !cache.count(name + "-ADVANCED"))
      text += "//ADVANCED property for variable: " + name + "\n" + name + "-ADVANCED:INTERNAL=1\n";
    if (!e.doc.empty()) {
      std::string doc = e.doc;
      for (char& c : doc)
        if (c == '\n') c = ' ';
      text += "//" + doc + "\n";
    }
    const bool quote = !e.value.empty() && (std::isspace(static_cast<unsigned char>(e.value.front())) || std::isspace(static_cast<unsigned char>(e.value.back())));
    // project() declares CMAKE_BUILD_TYPE, so one given with -D becomes a STRING
    const std::string type = name == "CMAKE_BUILD_TYPE" && e.type == "UNINITIALIZED" ? "STRING" : e.type;
    text += (name.find(':') == std::string::npos ? name : "\"" + name + "\"") + ":" + (type.empty() ? "STRING" : type) + "=" +
            (quote ? "'" + e.value + "'" : e.value) + "\n";
  }
  fs::create_directories(bin);
  std::ofstream f(bin + "/CMakeCache.txt", std::ios::binary);
  if (!f || !(f << text)) fail("cannot write " + bin + "/CMakeCache.txt");
}

// ---- configure -------------------------------------------------------------------------------------------------------
struct Define {
  std::string name, type, value;
  bool unset = false;  // -U: the name is a glob
};

Define parse_define(const std::string& s) {
  const std::size_t eq = s.find('=');
  if (eq == std::string::npos || eq == 0) fail("Parse error in command line argument: " + s + " (expected var:type=value)");
  Define d;
  d.name = s.substr(0, eq);
  d.value = s.substr(eq + 1);
  d.type = "UNINITIALIZED";  // a set(... CACHE <type>) of the project gives it its type
  if (const std::size_t colon = d.name.rfind(':'); colon != std::string::npos) {
    const std::string t = d.name.substr(colon + 1);
    if (t == "BOOL" || t == "PATH" || t == "FILEPATH" || t == "STRING" || t == "INTERNAL") {
      d.type = t;
      d.name.resize(colon);
    }
  }
  return d;
}

std::string bracket(const std::string& s) { return "[==[" + s + "]==]"; }  // a CMake argument taken as it is

struct Config {
  std::string src, bin, toolchain;
  std::vector<Define> defines;  // -D and -U, in order
  Args initial;                 // -C
  bool fresh = false;
};

int configure(const Config& c) {
  if (!fs::exists(c.src + "/CMakeLists.txt"))
    fail("The source directory \"" + c.src + "\" does not appear to contain CMakeLists.txt.");
  const std::string cache_file = c.bin + "/CMakeCache.txt";
  if (c.fresh) {
    fs::remove(cache_file);
    fs::remove_all(c.bin + "/CMakeFiles");
  }
  const std::vector<Entry> old = read_cache(cache_file);
  if (const std::string home = cached(old, "CMAKE_HOME_DIRECTORY"); !home.empty() && home != c.src)
    fail("The source \"" + c.src + "/CMakeLists.txt\" does not match the source \"" + home + "/CMakeLists.txt\" used to generate cache.");
  if (const std::string g = cached(old, "CMAKE_GENERATOR"); !g.empty() && g != "Ninja")
    fail("The build directory was generated by \"" + g + "\"; only Ninja is supported. Use --fresh or another directory.");

  State S(c.src, c.bin);
  S.sequential = true;  // as cmake runs a script
  std::set<std::string> inputs;  // the files the configure read: a change to one configures again
  S.read_file = [&](const std::string& path, std::string& out) {
    if (!slurp(path, out)) return false;
    inputs.insert(absolute(path));
    return true;
  };
  for (const Entry& e : old) S.set_cache(e.name, e.value, e.type, e.doc);
  auto& cache = S.impl()->cache;
  for (const Entry& e : old)
    if (e.name.size() > 9 && e.name.compare(e.name.size() - 9, 9, "-ADVANCED") == 0) {
      if (auto it = cache.find(e.name.substr(0, e.name.size() - 9)); it != cache.end()) it->second.props["ADVANCED"] = e.value;
      cache.erase(e.name);
    }
  for (const Define& d : c.defines) {
    if (!d.unset) {
      S.set_cache(d.name, d.value, d.type, "No help, variable specified on the command line.");
      continue;
    }
    for (auto it = cache.begin(); it != cache.end();)
      it = fnmatch(d.name.c_str(), it->first.c_str(), 0) == 0 ? cache.erase(it) : std::next(it);
  }
  // the flags of the environment, the first time, as CMake takes them
  const std::pair<const char*, const char*> env_flags[] = {{"CFLAGS", "CMAKE_C_FLAGS"}, {"CXXFLAGS", "CMAKE_CXX_FLAGS"},
      {"ASMFLAGS", "CMAKE_ASM_FLAGS"}, {"LDFLAGS", "CMAKE_EXE_LINKER_FLAGS"}, {"LDFLAGS", "CMAKE_SHARED_LINKER_FLAGS"},
      {"LDFLAGS", "CMAKE_MODULE_LINKER_FLAGS"}};
  for (const auto& [env, var] : env_flags)
    if (const char* v = std::getenv(env); v && *v && !cache.count(var)) S.set_cache(var, v, "STRING", "Flags from the environment.");
  S.set("CMAKE_COMMAND", g_self);
  S.set("CMAKE_CTEST_COMMAND", ctest_path());
  S.set("CMAKE_MAKE_PROGRAM", cache.count("CMAKE_MAKE_PROGRAM") ? cache["CMAKE_MAKE_PROGRAM"].value : "ninja");

  auto exec = [&](const std::string& code, const std::string& file) {
    if (S.exec(code, file).ok()) return true;
    std::printf("-- Configuring incomplete, errors occurred!\n");
    return false;
  };
  bool ok = true;
  for (const std::string& f : c.initial) ok = ok && exec("include(" + bracket(absolute(f)) + ")", "-C");
  std::string toolchain = c.toolchain;
  if (toolchain.empty() && cache.count("CMAKE_TOOLCHAIN_FILE")) toolchain = cache["CMAKE_TOOLCHAIN_FILE"].value;
  if (toolchain.empty())
    if (const char* e = std::getenv("CMAKE_TOOLCHAIN_FILE")) toolchain = e;
  if (ok && !toolchain.empty()) {
    if (toolchain[0] != '/') toolchain = fs::exists(c.bin + "/" + toolchain) ? c.bin + "/" + toolchain : absolute(toolchain);
    if (!fs::exists(toolchain)) fail("Could not find toolchain file: " + toolchain);
    S.set_cache("CMAKE_TOOLCHAIN_FILE", toolchain, "FILEPATH", "The CMake toolchain file.");
    ok = exec("include(" + bracket(toolchain) + ")", toolchain);
  }
  if (ok) {
    std::string top;
    if (!S.read_file(c.src + "/CMakeLists.txt", top)) fail("cannot read " + c.src + "/CMakeLists.txt");
    ok = exec(top, c.src + "/CMakeLists.txt");
  }
  write_cache(S, c.bin, c.src);
  if (!ok) return 1;
  std::printf("-- Configuring done\n");
  const nfcast::cmake::Result g = S.generate_ninja();
  if (!g.ok()) {
    std::fprintf(stderr, "CMake Generate step failed: %s\n", g.error.c_str());
    return 1;
  }
  // build.ninja configures again when a file the configure read has changed (not one the build directory holds)
  auto escape = [](const std::string& p) {
    std::string r;
    for (char ch : p) {
      if (ch == '$' || ch == ' ' || ch == ':') r += '$';
      r += ch;
    }
    return r;
  };
  auto quote = [](const std::string& p) {
    std::string r = "'";
    for (char ch : p) r += ch == '\'' ? std::string("'\\''") : ch == '$' ? std::string("$$") : std::string(1, ch);
    return r + "'";
  };
  std::string deps;
  for (const std::string& f : inputs)
    if (f.rfind(c.bin + "/", 0) != 0 && f.find('\n') == std::string::npos) deps += " " + escape(f);
  std::ofstream n(c.bin + "/build.ninja", std::ios::binary | std::ios::app);
  n << "\nrule RERUN_CMAKE\n  command = " << quote(g_self) << " --regenerate-during-build -S " << quote(c.src) << " -B " << quote(c.bin)
    << "\n  description = Re-running CMake\n  generator = 1\n  pool = console\n"
    << "build build.ninja: RERUN_CMAKE |" << deps << "\n";
  if (!deps.empty()) n << "build" << deps << ": phony\n";  // a file that is gone configures again, it is no error
  if (!n) fail("cannot write " + c.bin + "/build.ninja");
  std::printf("-- Generating done\n-- Build files have been written to: %s\n", c.bin.c_str());
  return 0;
}

// -L, -LA, -LH, -LAH: the cache after configuring (-N: without), one "NAME:TYPE=value" a line, sorted.
void list_cache(const std::string& bin, bool all, bool help) {
  std::vector<Entry> cache = read_cache(bin + "/CMakeCache.txt");
  if (cache.empty()) fail("could not load cache: " + bin + "/CMakeCache.txt");
  std::set<std::string> advanced;
  for (const Entry& e : cache)
    if (e.name.size() > 9 && e.name.compare(e.name.size() - 9, 9, "-ADVANCED") == 0 && State::is_true(e.value))
      advanced.insert(e.name.substr(0, e.name.size() - 9));
  std::sort(cache.begin(), cache.end(), [](const Entry& x, const Entry& y) { return x.name < y.name; });
  std::printf("-- Cache values\n");
  for (const Entry& e : cache) {
    // the compilers are advanced in CMake (its modules mark them)
    const bool compiler = e.type == "FILEPATH" && starts(e.name, "CMAKE_") && e.name.size() > 9 && e.name.compare(e.name.size() - 9, 9, "_COMPILER") == 0;
    if (e.type == "INTERNAL" || e.type == "STATIC" || e.type == "UNINITIALIZED" || (!all && (compiler || advanced.count(e.name)))) continue;
    if (help) std::printf("// %s\n", e.doc.c_str());
    std::printf("%s:%s=%s\n", e.name.c_str(), e.type.c_str(), e.value.c_str());
    if (help) std::printf("\n");
  }
}

void set_environment(const nfpresets::Preset& p) {
  for (const auto& [name, value] : p.environment) setenv(name.c_str(), value.c_str(), 1);
}

void list_presets(const std::string& src, const std::string& kind) {
  std::printf("Available %s presets:\n\n", kind.c_str());
  const auto all = nfpresets::list(src, kind);
  std::size_t width = 0;
  for (const auto& [name, shown] : all) width = std::max(width, name.size());
  for (const auto& [name, shown] : all) {
    if (shown.empty()) std::printf("  \"%s\"\n", name.c_str());
    else std::printf("  \"%s\"%*s - %s\n", name.c_str(), static_cast<int>(width - name.size()), "", shown.c_str());
  }
}

int configure_mode(const Args& a) {
  Config c;
  std::string src, bin, path, preset;
  bool view_only = false, listing = false, list_all = false, list_help = false, presets_listed = false;
  for (std::size_t k = 0; k < a.size(); ++k) {
    const std::string& s = a[k];
    // "-X value" and "-Xvalue"
    auto value = [&](std::size_t n) {
      if (s.size() > n) return s.substr(n);
      if (k + 1 >= a.size()) fail(s + " needs a value");
      return a[++k];
    };
    if (starts(s, "-S")) src = value(2);
    else if (starts(s, "-B")) bin = value(2);
    else if (starts(s, "-D")) c.defines.push_back(parse_define(value(2)));
    else if (starts(s, "-U")) c.defines.push_back(Define{value(2), "", "", true});
    else if (starts(s, "-C")) c.initial.push_back(value(2));
    else if (starts(s, "-G")) {
      if (const std::string g = value(2); g != "Ninja") fail("Could not create named generator " + g + ": only Ninja is supported.");
    } else if (s == "--toolchain") c.toolchain = value(s.size());
    else if (s == "--install-prefix") c.defines.push_back(Define{"CMAKE_INSTALL_PREFIX", "PATH", absolute(value(s.size()))});
    else if (s == "--fresh") c.fresh = true;
    else if (s == "--preset") preset = value(s.size());
    else if (starts(s, "--preset=")) preset = s.substr(9);
    else if (s == "--list-presets" || s == "--list-presets=configure") presets_listed = true;
    else if (s == "-N") view_only = true;
    else if (s == "-L" || s == "-LA" || s == "-LH" || s == "-LAH")
      listing = true, list_all = list_all || s.find('A') != std::string::npos, list_help = list_help || s.find('H') != std::string::npos;
    else if (s == "--regenerate-during-build") continue;  // the rule that configures again passes it
    else if (s == "--no-warn-unused-cli" || starts(s, "-Wno-") || s == "-Wdev" || s == "-Wdeprecated") {
    } else if (starts(s, "-")) fail("unknown option " + s);
    else if (path.empty()) path = s;
    else fail("more than one path: " + path + " and " + s);
  }
  if (presets_listed || !preset.empty()) {
    const std::string from = absolute(!src.empty() ? src : !path.empty() ? path : ".");
    if (presets_listed) {
      list_presets(from, "configure");
      return 0;
    }
    nfpresets::Preset p;
    try {
      p = nfpresets::load(from, "configure", preset);
    } catch (const nfpresets::Unusable& u) {
      std::fprintf(stderr, "CMake Error: %s\n", u.message.c_str());
      if (u.list_presets) list_presets(from, "configure");
      return 1;
    }
    if (const std::string g = p.get("generator"); !g.empty() && g != "Ninja")
      fail("Could not create named generator " + g + ": only Ninja is supported.");
    set_environment(p);
    src = from, path.clear();
    if (bin.empty()) bin = p.get("binaryDir");
    if (bin.empty()) fail("Invalid preset: \"" + preset + "\" has no binaryDir");
    if (bin[0] != '/') bin = from + "/" + bin;
    // the command line's -D and -U come after the preset's, so they win
    std::vector<Define> first;
    for (const auto& [name, v] : p.cache) first.push_back(Define{name, v.first.empty() ? "UNINITIALIZED" : v.first, v.second});
    c.defines.insert(c.defines.begin(), first.begin(), first.end());
    if (c.toolchain.empty()) c.toolchain = p.get("toolchainFile");
    if (const std::string d = p.get("installDir"); !d.empty())
      c.defines.insert(c.defines.begin(), Define{"CMAKE_INSTALL_PREFIX", "PATH", d});
  } else if (const char* g = std::getenv("CMAKE_GENERATOR"); g && *g && std::strcmp(g, "Ninja") != 0)
    fail(std::string("CMAKE_GENERATOR is ") + g + ": only Ninja is supported.");
  if (!path.empty()) {  // a build directory (it has a cache), else a source directory
    const std::string p = absolute(path);
    const std::string home = cached(read_cache(p + "/CMakeCache.txt"), "CMAKE_HOME_DIRECTORY");
    if (!home.empty()) {
      if (bin.empty()) bin = p;
      if (src.empty()) src = home;
    } else if (src.empty()) {
      src = p;
    }
  }
  if (src.empty() && bin.empty()) fail("No source or build directory given.");
  if (bin.empty()) bin = ".";
  c.bin = absolute(bin);
  if (src.empty()) src = cached(read_cache(c.bin + "/CMakeCache.txt"), "CMAKE_HOME_DIRECTORY");
  c.src = absolute(src.empty() ? "." : src);
  const int status = view_only ? 0 : configure(c);
  if (status == 0 && listing) list_cache(c.bin, list_all, list_help);
  return status;
}

// ---- -P --------------------------------------------------------------------------------------------------------------
int script_mode(const Args& all, std::size_t at) {
  if (at + 1 >= all.size()) fail("-P needs a script");
  const std::string script = absolute(all[at + 1]);
  State S;
  S.sequential = true;
  for (std::size_t k = 0; k < at; ++k) {
    if (!starts(all[k], "-D")) fail("unknown option before -P: " + all[k]);
    if (all[k].size() == 2 && k + 1 >= at) fail("-D needs a value");
    const Define d = parse_define(all[k].size() > 2 ? all[k].substr(2) : all[++k]);
    S.set_cache(d.name, d.value, d.type);
  }
  S.set("CMAKE_COMMAND", g_self);
  S.set("CMAKE_SCRIPT_MODE_FILE", script);
  S.set("CMAKE_ARGC", std::to_string(all.size() + 1));
  S.set("CMAKE_CTEST_COMMAND", ctest_path());
  S.set("CMAKE_ARGV0", g_self);
  for (std::size_t k = 0; k < all.size(); ++k) S.set("CMAKE_ARGV" + std::to_string(k + 1), all[k]);
  std::string code;
  if (!slurp(script, code)) fail("Error processing file: " + script);
  return S.exec(code, script).ok() ? 0 : 1;
}

// ---- --build, --install ----------------------------------------------------------------------------------------------
int build_mode(const Args& all_args) {
  Args a = all_args;
  // --preset: the build directory, targets and jobs of a build preset; what the command line says comes after
  std::string preset;
  bool presets_listed = false;
  for (std::size_t k = 0; k < a.size() && a[k] != "--";) {
    if (a[k] == "--preset" && k + 1 < a.size()) preset = a[k + 1], a.erase(a.begin() + static_cast<long>(k), a.begin() + static_cast<long>(k) + 2);
    else if (starts(a[k], "--preset=")) preset = a[k].substr(9), a.erase(a.begin() + static_cast<long>(k));
    else if (a[k] == "--list-presets") presets_listed = true, a.erase(a.begin() + static_cast<long>(k));
    else ++k;
  }
  if (presets_listed) {
    list_presets(absolute("."), "build");
    return 0;
  }
  if (!preset.empty()) {
    const nfpresets::Preset p = nfpresets::load(absolute("."), "build", preset);
    set_environment(p);
    Args from;
    const bool dir_given = !a.empty() && a[0][0] != '-';
    if (!dir_given) {
      if (p.get("binaryDir").empty()) fail("Invalid preset: \"" + preset + "\" has no configurePreset with a binaryDir");
      from.push_back(p.get("binaryDir"));
    } else
      from.push_back(a[0]), a.erase(a.begin());
    if (const std::string t = p.get("targets"); !t.empty()) {
      from.push_back("--target");
      for (const std::string& one : State::split_list(t)) from.push_back(one);
    }
    if (const std::string j = p.get("jobs"); !j.empty()) from.push_back("-j" + j);
    if (p.get("verbose") == "TRUE") from.push_back("-v");
    if (p.get("cleanFirst") == "TRUE") from.push_back("--clean-first");
    from.insert(from.end(), a.begin(), a.end());
    if (const std::string n = p.get("nativeToolOptions"); !n.empty()) {
      if (std::find(from.begin(), from.end(), "--") == from.end()) from.push_back("--");
      for (const std::string& one : State::split_list(n)) from.push_back(one);
    }
    a = from;
  }
  if (a.empty()) fail("--build needs a directory");
  const std::string dir = a[0];
  const std::vector<Entry> cache = read_cache(dir + "/CMakeCache.txt");
  if (cache.empty()) fail("could not load cache: " + dir + "/CMakeCache.txt");
  std::string ninja = cached(cache, "CMAKE_MAKE_PROGRAM");
  if (ninja.empty()) ninja = "ninja";
  Args targets, flags, native;
  bool clean_first = false;
  std::string jobs;
  for (std::size_t k = 1; k < a.size(); ++k) {
    const std::string& s = a[k];
    auto value = [&] {
      if (k + 1 >= a.size()) fail(s + " needs a value");
      return a[++k];
    };
    if (s == "--") {
      native.assign(a.begin() + static_cast<long>(k) + 1, a.end());
      break;
    } else if (s == "-t" || s == "--target") {
      targets.push_back(value());
      while (k + 1 < a.size() && a[k + 1][0] != '-') targets.push_back(a[++k]);
    } else if (s == "-j" || s == "--parallel") {
      if (k + 1 < a.size() && !a[k + 1].empty() && a[k + 1].find_first_not_of("0123456789") == std::string::npos) jobs = a[++k];
    } else if (starts(s, "-j")) jobs = s.substr(2);
    else if (s == "-v" || s == "--verbose") flags.push_back("-v");
    else if (s == "--clean-first") clean_first = true;
    else if (s == "--config") value();  // the generator has one configuration
    else fail("unknown --build option " + s);
  }
  if (jobs.empty())
    if (const char* e = std::getenv("CMAKE_BUILD_PARALLEL_LEVEL")) jobs = e;
  if (!jobs.empty()) flags.push_back("-j" + jobs);
  const Args base{ninja, "-C", dir};
  auto ninja_run = [&](const Args& more) {
    Args v = base;
    v.insert(v.end(), flags.begin(), flags.end());
    v.insert(v.end(), more.begin(), more.end());
    return run(v);
  };
  bool clean = clean_first;
  Args build;
  for (const std::string& t : targets) {
    if (t == "clean") clean = true;
    else if (t == "help") return ninja_run({"-t", "targets"});
    else build.push_back(t);
  }
  if (clean)
    if (const int r = ninja_run({"-t", "clean"}); r != 0) return r;
  if (clean && build.empty() && !targets.empty() && !clean_first) return 0;
  build.insert(build.end(), native.begin(), native.end());
  return ninja_run(build);
}

int install_mode(const Args& a) {
  if (a.empty()) fail("--install needs a directory");
  const std::string dir = absolute(a[0]);
  std::string prefix, component;
  for (std::size_t k = 1; k < a.size(); ++k) {
    const std::string& s = a[k];
    auto value = [&] {
      if (k + 1 >= a.size()) fail(s + " needs a value");
      return a[++k];
    };
    if (s == "--prefix") prefix = absolute(value());
    else if (s == "--component") component = value();
    else if (s == "--config") value();
    else if (s == "-v" || s == "--verbose") {
    } else fail("unknown --install option " + s);
  }
  const std::string script = dir + "/CMakeFiles/nfcast_install.sh";
  if (!fs::exists(script)) fail("not a generated build directory: " + dir);
  if (!prefix.empty()) setenv("NF_PREFIX", prefix.c_str(), 1);
  else unsetenv("NF_PREFIX");
  setenv("NF_COMPONENT", component.c_str(), 1);
  return run({"/bin/sh", script});
}

}  // namespace

int ctest_main(const std::vector<std::string>& args);  // ctest.cpp

int main(int argc, char** argv) {
  std::error_code ec;
  g_self = fs::read_symlink("/proc/self/exe", ec).string();
  if (ec) g_self = absolute(argv[0]);
  const Args a(argv + 1, argv + argc);
  const std::string called = fs::path(argv[0]).filename().string();
  if (called.size() >= 5 && called.compare(called.size() - 5, 5, "ctest") == 0) return ctest_main(a);
  try {
    if (a.empty()) fail("usage: nfcxx cmake [options] <path-to-source | path-to-build> | --build <dir> | --install <dir> | -E <command> | -P <script>");
    const Args rest(a.begin() + 1, a.end());
    if (a[0] == "--version") {
      std::printf("cmake version 3.28.0 (nfcast-cmake)\n");
      return 0;
    }
    if (a[0] == "-E") return command_mode(rest);
    if (a[0] == "--build") return build_mode(rest);
    if (a[0] == "--install") return install_mode(rest);
    for (std::size_t k = 0; k < a.size(); ++k)
      if (a[k] == "-P") return script_mode(a, k);
    return configure_mode(a);
  } catch (const nfpresets::Unusable& u) {
    std::fprintf(stderr, "CMake Error: %s\n", u.message.c_str());
    return 1;
  } catch (const std::string& why) {  // presets
    std::fprintf(stderr, "CMake Error: %s\n", why.c_str());
    return 1;
  } catch (const Error& e) {
    std::fprintf(stderr, "CMake Error: %s\n", e.message.c_str());
  } catch (const fs::filesystem_error& e) {
    std::fprintf(stderr, "CMake Error: %s\n", e.what());
  }
  return 1;
}
