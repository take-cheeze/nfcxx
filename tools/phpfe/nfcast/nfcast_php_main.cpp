// nfcast-php: a PHP program lowered by tools/phpfe (php_lower's Path B IR) run by nfcast's IR interpreter
// (lib/ast/rb/nfcast_rb.cpp) against the PHP runtime (tools/phpfe/runtime), with no compiler: what runtime/driver.c does
// for a compiled program, for the IR. docs/notes/poly.md, "PHP on nfcast"; tests/nfcast-php/run.sh.
//
//   nfcast-php [-p NAME=FILE.ir]... ENTRY.ir SCRIPT.php [ARGS...]
//
// Each -p is a prelude (runtime/spl.php lowered with `php_lower --id spl`, ...): its php_file_NAME runs first, in order,
// as phprt_run_prelude does. ENTRY.ir is the program's file lowered with `--id 0`; it is registered as SCRIPT.php (the
// path __FILE__ and include name) and run as the CLI runs it. The runtime's functions are found in this executable,
// which is linked -rdynamic.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <stdlib.h>
#include <fstream>
#include <sstream>
#include <string>

#include "nfcast_rb.hpp"

extern "C" {
struct PV;
struct PObj;
struct PClass;
typedef void (*PFn)(PV*, PV*, int, PObj*, PClass*);
void phprt_init(void);
void phprt_run_prelude(PFn fn);
void phprt_reg_file(const char* path, PFn fn);
void phprt_init_globals(int argc, char** argv, const char* script);
void phprt_run_main(const char* path);
void phprt_shutdown(void);
}

static PFn load_file(const char* ir_path, const std::string& id) {
  std::ifstream in(ir_path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "nfcast-php: cannot read %s\n", ir_path);
    std::exit(2);
  }
  std::stringstream ss;
  ss << in.rdbuf();
  std::string err;
  nfcast_rb::Module* m = nfcast_rb::load(ss.str(), &err);  // kept for the life of the process: the runtime holds its functions
  if (!m) {
    std::fprintf(stderr, "nfcast-php: %s: %s\n", ir_path, err.c_str());
    std::exit(2);
  }
  void* fn = nfcast_rb::function_address(m, ("php_file_" + id).c_str());
  if (!fn) {
    std::fprintf(stderr, "nfcast-php: %s has no php_file_%s\n", ir_path, id.c_str());
    std::exit(2);
  }
  return reinterpret_cast<PFn>(fn);
}

int main(int argc, char** argv) {
  int i = 1;
  phprt_init();
  for (; i + 1 < argc && std::strcmp(argv[i], "-p") == 0; i += 2) {
    const char* eq = std::strchr(argv[i + 1], '=');
    if (!eq) {
      std::fprintf(stderr, "nfcast-php: -p NAME=FILE.ir\n");
      return 2;
    }
    phprt_run_prelude(load_file(eq + 1, std::string(argv[i + 1], size_t(eq - argv[i + 1]))));
  }
  if (argc < i + 2) {
    std::fprintf(stderr, "usage: nfcast-php [-p NAME=FILE.ir]... ENTRY.ir SCRIPT.php [ARGS...]\n");
    return 2;
  }
  PFn entry = load_file(argv[i], "0");
  // registered by its absolute path, as php-build.sh registers the compiled files: include resolves names against them
  char real[PATH_MAX];
  const char* script = realpath(argv[i + 1], real) ? real : argv[i + 1];
  phprt_reg_file(script, entry);
  phprt_init_globals(argc - (i + 1), argv + i + 1, script);
  phprt_run_main(script);
  phprt_shutdown();
  std::fflush(stdout);
  return 0;
}
