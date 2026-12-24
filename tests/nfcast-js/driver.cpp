// Runs a JavaScript file on nfcast-js (tests/nfcast-js/run.sh): stdout is the program's (console.log), an uncaught
// exception goes to stderr and exits 1. NFCAST_JS_GC_STRESS=1 collects at every safe point.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include <sys/resource.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

#include "nfcast_js.hpp"
#ifdef NFCAST_JS_AOT  // built with the output of tools/nfcast-js-aot: what registers its tables (run.sh writes it)
#include "nfcast_js_aot.hpp"
void register_aot_tables();
#endif

static bool read_file(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::stringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

using nfcast::js::CallArgs;
using nfcast::js::NRes;
using nfcast::js::State;

// What test262's harness expects of its host ($262), in the realm that runs; no agents.
static nfcast::js::Value make_host(State& S) {
  nfcast::js::Value host = S.object();
  S.set_global("$262", host);
  S.set(host, "createRealm", S.native("createRealm", [](State& S, const CallArgs&, void*) {
    int was = S.enter_realm(S.create_realm());
    nfcast::js::Value made = make_host(S);
    S.enter_realm(was);
    return NRes::ret(made);
  }));
  S.set(host, "global", S.global());
  S.set(host, "detachArrayBuffer", S.native("detachArrayBuffer", [](State& S, const CallArgs& a, void*) {
    if (!S.detach_buffer(a[0])) return S.error("TypeError", "detachArrayBuffer: not an ArrayBuffer");
    return NRes::ret(nfcast::js::Value::null());
  }));
  S.set(host, "evalScript", S.native("evalScript", [](State& S, const CallArgs& a, void*) {
    std::string src;
    if (!S.to_string(a[0], &src)) return NRes::err();
    nfcast::js::Result r = S.exec(src, "<evalScript>");
    if (!r.ok()) return S.raise(r.value);
    return NRes::ret(r.value);
  }));
  S.set(host, "gc", S.native("gc", [](State&, const CallArgs&, void*) { return NRes::ret(); }));
  return host;
}

static void set_up(State& S) {
  make_host(S);
  if (const char* c_stack = getenv("NFCAST_JS_C_STACK")) S.max_c_stack = static_cast<std::size_t>(atol(c_stack));  // bytes
  const char* stress = getenv("NFCAST_JS_GC_STRESS");
  S.gc_stress = stress && *stress == '1';
  S.module_loader = [](const std::string& specifier, const std::string& referrer, std::string& name, std::string& source) {
    std::string dir = referrer.substr(0, referrer.rfind('/') == std::string::npos ? 0 : referrer.rfind('/') + 1);
    std::string path = specifier.empty() || specifier[0] == '/' ? specifier : dir + specifier;
    char* real = realpath(path.c_str(), nullptr);
    if (!real) return false;
    name = real;
    free(real);
    return read_file(name, source);
  };
}

static void aot_set_up() {  // before the first State
#ifdef NFCAST_JS_AOT
  if (!getenv("NFCAST_JS_AOT_OFF")) register_aot_tables();
  if (const char* seed = getenv("NFCAST_JS_AOT_STRESS")) nfcast::js::aot_stress = static_cast<std::uint32_t>(atol(seed));
#endif
}

static int run_file(State& S, const std::string& file, const std::string& as, const std::string& module) {
  std::string src;
  if (!read_file(file, src)) {
    fprintf(stderr, "driver: cannot read %s\n", file.c_str());
    return 2;
  }
  nfcast::js::Result r = S.exec(src, as);
  if (r.status != nfcast::js::Result::Error && !module.empty()) r = S.exec_module(module);
  fflush(stdout);
#ifdef NFCAST_JS_AOT
  if (getenv("NFCAST_JS_AOT_STATS")) fprintf(stderr, "aot: %d of %d functions lowered\n", nfcast::js::aot_stats.attached, nfcast::js::aot_stats.compiled);
#endif
  if (r.status == nfcast::js::Result::Error) {
    fprintf(stderr, "Uncaught %s%s%s\n%s\n", r.exc_type.c_str(), r.exc_type.empty() ? "" : ": ", r.message.c_str(), r.stack.c_str());
    return 1;
  }
  return 0;
}

// --serve OUT ERR SECONDS (test262.py): each line of stdin, FILE<tab>AS<tab>MODULE, is run in a fork of this process, whose
// State is set up and has run nothing; its output goes to the files OUT and ERR and its wait status to stdout.
static int serve(const char* out, const char* err, unsigned seconds) {
  aot_set_up();
  State S;
  set_up(S);
  std::string line;
  for (int c; (c = getchar()) != EOF;) {
    if (c != '\n') {
      line.push_back(static_cast<char>(c));
      continue;
    }
    std::size_t a = line.find('\t'), b = line.find('\t', a + 1);
    if (a == std::string::npos || b == std::string::npos) return 2;
    pid_t pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
#ifndef __SANITIZE_ADDRESS__  // its shadow memory is address space too: ASAN_OPTIONS=hard_rss_limit_mb there
      rlimit lim = {rlim_t(2) << 30, rlim_t(2) << 30};  // a test that allocates without end fails, not the machine
      setrlimit(RLIMIT_AS, &lim);
#endif
      alarm(seconds);
      int fo = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600), fe = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (fo < 0 || fe < 0) _exit(2);
      dup2(fo, 1);
      dup2(fe, 2);
      int code = run_file(S, line.substr(0, a), line.substr(a + 1, b - a - 1), line.substr(b + 1));
      fflush(stderr);
      _exit(code);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return 2;
    printf("%d\n", WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status));
    fflush(stdout);
    line.clear();
  }
  return 0;
}

// FILE.js [--as NAME] [--module PATH]: runs FILE.js as a script under NAME (what its import() calls are relative to),
// then PATH as a module. A module specifier is a path relative to the importing file.
int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s FILE.js [--as NAME] [--module PATH] | --serve OUT ERR SECONDS\n", argv[0]);
    return 2;
  }
  if (argc == 5 && std::string(argv[1]) == "--serve") return serve(argv[2], argv[3], static_cast<unsigned>(atoi(argv[4])));
  std::string as = argv[1], module;
  for (int i = 2; i + 1 < argc; i += 2) {
    if (std::string(argv[i]) == "--as") as = argv[i + 1];
    else if (std::string(argv[i]) == "--module") module = argv[i + 1];
  }
  aot_set_up();
  State S;
  set_up(S);
  return run_file(S, argv[1], as, module);
}
