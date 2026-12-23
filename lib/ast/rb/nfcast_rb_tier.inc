// The compile behind nfcast-rb's compiled tier, shared by the host (nfcast_rb_main.cpp) and the World
// (nfcast_rb_world.cpp): the module's IR through pathb-qbe-emit, QBE, qbe-as and ld (or cc -shared) into a shared object that
// use_compiled loads, kept in a cache directory under the digest of the IR, the tools and the runtime it links against.
//   NFCAST_RB_CACHE=DIR  (default ${XDG_CACHE_HOME:-~/.cache}/nfcast-rb), NFCAST_RB_EMIT, QBE, CC, NFCAST_RB_VERBOSE
//   NFCAST_RB_AS=FILE    qbe-as (default: the repository's build/qbe-as/qbe-as on x86-64 Linux, when it is built and CC is not
//                        set; on arm64 Linux only when this names it); cc: assemble and link with $CC. What qbe-as refuses
//                        goes to $CC too.
#ifndef NFCAST_RB_ROOT
#define NFCAST_RB_ROOT "."
#endif

namespace nfcast_rb_tier {

const char* env_or(const char* name, const char* fallback) {
  const char* v = std::getenv(name);
  return v && *v ? v : fallback;
}
bool verbose() { return std::getenv("NFCAST_RB_VERBOSE") && *std::getenv("NFCAST_RB_VERBOSE") == '1'; }

// FNV-1a, twice with different offsets: a 128-bit name for the cache entry
std::uint64_t fnv(const std::string& s, std::uint64_t h) {
  for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
  return h;
}
std::string file_identity(const std::string& path) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0) return path + ":missing";
  return path + ":" + std::to_string(st.st_size) + ":" + std::to_string(st.st_mtime);
}

std::string quote(const std::string& s) {
  std::string out = "'";
  for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

struct Tier {
  std::string ir_text, dir, key, so, emit, emit_cmd, qbe, as, cc;
  std::string tmp;  // the compile's temporary files' prefix (compile_command)
  std::uint64_t after = 2000;
  bool started = false;
};

bool ensure_dir(const std::string& d) {
  std::string cur;
  for (std::size_t i = 0; i <= d.size(); ++i) {
    if (i == d.size() || (d[i] == '/' && i > 0)) {
      cur = d.substr(0, i);
      if (mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) return false;
    }
  }
  struct stat st;
  // the cache's objects are loaded into this process: a directory another user can write to is refused
  return stat(d.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() && (st.st_mode & 022) == 0;
}

// runtime: the file that holds the runtime the object calls (the host executable, or a shared library of it)
bool tier_setup(Tier& t, const std::string& ir_text, const std::string& runtime) {
  t.ir_text = ir_text;
  const char* xdg = std::getenv("XDG_CACHE_HOME");
  std::string base = xdg && *xdg ? xdg : std::string(env_or("HOME", "/tmp")) + "/.cache";
  t.dir = env_or("NFCAST_RB_CACHE", (base + "/nfcast-rb").c_str());
  t.emit = env_or("NFCAST_RB_EMIT", NFCAST_RB_ROOT "/build/mrbbc-scripts/pathb-qbe-emit");
  // (the object reaches the host's data, mrbbc's mrbbc_rt_*, through the GOT: --extern-data-got)
  t.emit_cmd = quote(t.emit) + " --extern-data-got \"$1\"";
  const std::string script_emit = quote(NFCAST_RB_ROOT "/scripts/mrb.rb") + " " +
                                  quote(NFCAST_RB_ROOT "/scripts/pathb-qbe-emit.rb") + " --extern-data-got \"$1\"";
  if (!std::getenv("NFCAST_RB_EMIT")) {
    if (access(t.emit.c_str(), X_OK) != 0) {
      // the emitter as a script (setup-mrbbc-scripts.rb builds the native one)
      t.emit = NFCAST_RB_ROOT "/scripts/pathb-qbe-emit.rb";
      t.emit_cmd = script_emit;
    } else {
      // a native emitter built from an older tree can refuse IR the current lowerer writes: the script is the reference
      t.emit_cmd = "{ " + t.emit_cmd + " || " + script_emit + "; }";
    }
  }
  t.qbe = env_or("QBE", NFCAST_RB_ROOT "/build/qbe/qbe");
  t.cc = env_or("CC", "cc");
  t.as.clear();
#if defined(__x86_64__) && defined(__linux__)
  t.as = env_or("NFCAST_RB_AS", *env_or("CC", "") ? "cc" : NFCAST_RB_ROOT "/build/qbe-as/qbe-as");
#elif defined(__aarch64__) && defined(__linux__)
  t.as = env_or("NFCAST_RB_AS", "cc");
#endif
  if (t.as == "cc" || (!t.as.empty() && access(t.as.c_str(), X_OK) != 0)) t.as.clear();
  t.after = std::strtoull(env_or("NFCAST_RB_TIER_AFTER", "2000"), nullptr, 10);
  // the entry's name: the IR, the tools that compile it and the runtime it links against (this executable)
  // (the first line names the module after the file it was lowered from, a temporary one: not part of the key)
  std::string id = ir_text.substr(ir_text.find('\n') + 1) + "\n" + file_identity(t.emit) + "\n" + file_identity(t.qbe) +
                   "\n" + t.cc + "\n" + (t.as.empty() ? "" : file_identity(t.as) + "\n") + file_identity(runtime);
  char buf[40];
  std::snprintf(buf, sizeof buf, "%016llx%016llx", static_cast<unsigned long long>(fnv(id, 14695981039346656037ull)),
                static_cast<unsigned long long>(fnv(id, 0x6c62272e07bb0142ull)));
  t.key = buf;
  if (!ensure_dir(t.dir)) {
    if (verbose()) std::fprintf(stderr, "nfcast-rb: cache %s unusable; interpreting only\n", t.dir.c_str());
    return false;
  }
  t.so = t.dir + "/" + t.key + ".so";
  return true;
}

// The compile as a shell command: the IR is written beside the entry first (with the on-stack replacement entries, and
// without them: the fallback should the first not compile), each step writes a temporary file, and the object is renamed
// into place last (a reader sees the whole object or none).
std::string compile_command(Tier& t) {
  t.tmp = t.dir + "/." + t.key + "." + std::to_string(getpid());
  const std::string& tmp = t.tmp;
  std::string link = quote(t.cc) + " -shared -Wl,-Bsymbolic -o " + quote(tmp + ".so") + " " + quote(tmp + ".s");
  if (!t.as.empty())  // the object needs nothing of cc's start files and libraries: its undefined symbols are the host's
    link = "{ { " + quote(t.as) + " -o " + quote(tmp + ".o") + " " + quote(tmp + ".s") +
           " && ld -shared --eh-frame-hdr -Bsymbolic -o " + quote(tmp + ".so") + " " + quote(tmp + ".o") + "; } || " + link + "; }";
  return "set -e; trap 'rm -f " + quote(tmp) + ".*' EXIT; build() { " + t.emit_cmd + " > " + quote(tmp + ".ssa") +
         " && " + quote(t.qbe) + " " + quote(tmp + ".ssa") + " > " + quote(tmp + ".s") + " && " + link + "; }; build " +
         quote(tmp + ".ir") + " || build " + quote(tmp + ".plain.ir") + "; mv -f " + quote(tmp + ".so") + " " + quote(t.so);
}
// the module the tier compiles: the program's IR and its functions' on-stack replacement entries (nfcast_rb::osr_ir)
std::string compiled_ir(const std::string& ir_text) { return ir_text + nfcast_rb::osr_ir(ir_text); }
bool write_ir_copy(Tier& t) {
  std::ofstream o(t.tmp + ".ir", std::ios::binary), plain(t.tmp + ".plain.ir", std::ios::binary);
  o << compiled_ir(t.ir_text);
  plain << t.ir_text;
  return o && plain;
}

bool compile_sync(Tier& t) {
  std::string cmd = "{ " + compile_command(t) + "; } > /dev/null 2>&1";
  if (!write_ir_copy(t)) return false;
  return std::system(cmd.c_str()) == 0;
}

void compile_detached(Tier& t) {
  std::string cmd = compile_command(t);
  pid_t pid = fork();
  if (pid < 0) return;
  if (pid == 0) {
    // a grandchild in its own session: the compile outlives this program, and leaves no zombie. It writes the IR it
    // compiles itself (the on-stack replacement entries take a parse of the module): the program goes on meanwhile.
    setsid();
    if (fork() != 0) _exit(0);
    if (!write_ir_copy(t)) _exit(1);
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
      dup2(null, 0);
      dup2(null, 1);
      dup2(null, 2);
    }
    execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  waitpid(pid, nullptr, 0);
}

}  // namespace nfcast_rb_tier
