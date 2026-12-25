// nfcast-rb's World: several modules in one runtime (nfcast_rb_world.hpp; docs/notes/nfcast-rb.md, "Several modules and
// run-time definitions").
#include "nfcast_rb_world.hpp"

#include <alloca.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>

extern "C" {
#include "mrbrt.h"
#include "nfcast_rb_tier.inc"
}

namespace nfcast_rb {

namespace {

World* g_world = nullptr;

using UserCall = void (*)(int, MV*, MV*, MV*, long);
using UserCallKw = void (*)(int, MV*, MV*, MV*, long, long);
using UserYield = void (*)(MV*, const MV*, MV*, long);
using Entry0 = void (*)(MV*);

std::string quote(const std::string& s) {
  std::string out = "'";
  for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

bool read_file(const std::string& path, std::string* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::stringstream s;
  s << in.rdbuf();
  *out = s.str();
  return true;
}

// the largest N of the module's functions named PREFIX<N>, plus 1 (or lo when it has none)
int end_of(Module* m, const char* prefix, int lo) {
  const std::size_t k = std::strlen(prefix);
  int end = lo;
  for (const std::string& n : function_names(m)) {
    if (n.size() <= k || n.compare(0, k, prefix) != 0 || n.find_first_not_of("0123456789", k) != std::string::npos) continue;
    end = std::max(end, std::atoi(n.c_str() + k) + 1);
  }
  return end;
}

void error_from(const MrbbcCallError& e, RunError* err) {
  if (!err) return;
  err->kind = e.kind[0] ? e.kind : "RuntimeError";
  err->message = e.message;
  err->syntax = err->compile = false;
  err->exception = e.exception;
}

void module_hook(int id, MV* ret, MV* argv, MV* blk, long argc, long kw) {
  if (g_world) g_world->user_call(id, ret, argv, blk, argc, kw);
}

// The prelude: a module the World compiles when C first calls a builtin by name (World::call). send of a name known at run
// time runs the receiver's builtin of the name (lower_send_family), for each count of arguments.
const char kPrelude[] =
    "def __nfcast_send0(r, n) = r.__send__(n)\n"
    "def __nfcast_send1(r, n, a) = r.__send__(n, a)\n"
    "def __nfcast_send2(r, n, a, b) = r.__send__(n, a, b)\n"
    "def __nfcast_send3(r, n, a, b, c) = r.__send__(n, a, b, c)\n"
    "def __nfcast_sendb0(r, n, &k) = r.__send__(n, &k)\n"
    "def __nfcast_sendb1(r, n, a, &k) = r.__send__(n, a, &k)\n"
    // builtins a send of a run-time name does not reach: lowered as plain sends here (World::send calls __nfcast_m_<name>)
    "def __nfcast_m_message(r) = r.message\n"
    "def __nfcast_m_backtrace(r) = r.backtrace\n"
    // an IO's, which a native reads and writes a stream with (a Marshal dump to a File, a load from one)
    "def __nfcast_m_getc(r) = r.getc\n"
    "def __nfcast_m1_write(r, a) = r.write(a)\n"
    "def __nfcast_m1_read(r, a) = r.read(a)\n"
    "class ScriptError < Exception; end\n"
    "class SyntaxError < ScriptError; end\n"
    "nil\n";

}  // namespace

// ---- the stand-in compile ----

namespace {

// COMPACT_IR: the lowering's inline paths and per-site caches speed compiled code, but the interpreter has to build their
// nodes and walk them: calls to the runtime instead load twice as fast and run method-heavy code faster. (Not
// --shared-dispatch or --flat-dispatch: a shared dispatcher interprets slower.)
const char* const interpreted_flags = " --no-ic --no-flt-inline --no-enter-inline --no-send-ic-inline";
// a runtime with source positions (MRBBC_SOURCE_POSITIONS, whose frame records are larger) runs modules lowered with them,
// from the source's debug information
#if MRBBC_SOURCE_POSITIONS
const char* const position_flags = " --source-positions";
const char* const mrbc_position_flags = " -g";
#else
const char* const position_flags = "";
const char* const mrbc_position_flags = "";
#endif
// (the frame records' other shape, MRBBC_GC_SPLIT)
#if MRBBC_GC_SPLIT
const char* const record_flags = " --gc-split";
#else
const char* const record_flags = "";
#endif

// ---- IR_CACHE (PipelineCompiler) ----

std::string file_stamp(const std::string& path) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return "";
  return path + ":" + std::to_string(st.st_size) + ":" + std::to_string(st.st_mtim.tv_sec) + "." +
         std::to_string(st.st_mtim.tv_nsec) + "\n";
}

// the files the compile command names (quotes off), and for a bin/NAME script the .rb files of the directory above
std::string tool_identity(const std::string& command, const std::string& lower) {
  std::string id = command + "\n" + file_stamp(lower), word;
  std::istringstream words(command);
  while (words >> word) {
    if (word.size() > 1 && word.front() == '\'' && word.back() == '\'') word = word.substr(1, word.size() - 2);
    id += file_stamp(word);
    const std::size_t bin = word.rfind("/bin/");
    if (bin == std::string::npos) continue;
    const std::string dir = word.substr(0, bin);
    std::vector<std::string> beside;
    if (DIR* d = opendir(dir.c_str())) {
      while (const dirent* e = readdir(d)) {
        const std::string f = e->d_name;
        if (f.size() > 3 && f.compare(f.size() - 3, 3, ".rb") == 0) beside.push_back(dir + "/" + f);
      }
      closedir(d);
    }
    std::sort(beside.begin(), beside.end());
    for (const std::string& f : beside) id += file_stamp(f);
  }
  return id;
}

// the directory, made 0700; false for one another user could write to (its IR is run in this process)
bool own_dir(const std::string& d) {
  for (std::size_t i = 1; i <= d.size(); ++i)
    if (i == d.size() || d[i] == '/')
      if (mkdir(d.substr(0, i).c_str(), 0700) != 0 && errno != EEXIST) return false;
  struct stat st;
  return stat(d.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() && (st.st_mode & 022) == 0;
}

// FNV-1a with two offsets: a 128-bit name
std::string entry_name(const std::string& id) {
  std::uint64_t a = 14695981039346656037ull, b = 0x6c62272e07bb0142ull;
  for (unsigned char c : id) {
    a = (a ^ c) * 1099511628211ull;
    b = (b ^ c) * 1099511628211ull;
  }
  char buf[40];
  std::snprintf(buf, sizeof buf, "%016llx%016llx", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
  return buf;
}

}  // namespace

PipelineCompiler::PipelineCompiler(std::string mrbc_command, std::string lower_path, std::string tmp_dir)
    : mrbc_(std::move(mrbc_command)), lower_(std::move(lower_path)), tmp_(std::move(tmp_dir)) {
  if (tmp_.empty()) {
    const char* t = std::getenv("TMPDIR");
    std::string base = t && *t ? t : "/tmp";
    char buf[4096];
    std::snprintf(buf, sizeof buf, "%s/nfcast-rb-world.XXXXXX", base.c_str());
    if (mkdtemp(buf)) tmp_ = buf;
  }
  const char* dir = std::getenv("NFCAST_RB_IR_CACHE");
  if (dir && *dir && own_dir(dir)) {
    cache_ = dir;
    tools_ = tool_identity(mrbc_, lower_) + interpreted_flags + position_flags + record_flags;
  }
}

bool PipelineCompiler::compile(const CompileRequest& req, std::string* ir, std::string* err, bool* syntax_error) {
  *syntax_error = false;
  std::string entry;
  if (!cache_.empty()) {
    // each part with its length, so two requests never join into the same text
    std::string id;
    auto part = [&](const std::string& v) { id += std::to_string(v.size()) + ":" + v; };
    part(tools_);
    part(req.filename);
    part(std::to_string(req.method_base) + "," + std::to_string(req.block_base));
    for (const std::string& n : req.extern_names) part(n);
    part(req.source);
    entry = cache_ + "/" + entry_name(id) + ".ir";
    if (read_file(entry, ir) && !ir->empty()) return true;
  }
  if (tmp_.empty()) {
    *err = "no temporary directory for the compile";
    return false;
  }
  const std::string base = tmp_ + "/m" + std::to_string(getpid()) + "_" + std::to_string(serial_++);
  const std::string rb = base + ".rb", rite = base + ".rite", names = base + ".names", out = base + ".ir",
                    log = base + ".log";
  {
    std::ofstream f(rb, std::ios::binary);
    f << req.source;
    std::ofstream n(names, std::ios::binary);
    for (const std::string& s : req.extern_names) n << s << "\n";
    if (!f || !n) {
      *err = "cannot write " + rb;
      return false;
    }
  }
  auto cleanup = [&] {
    for (const std::string& p : {rb, rite, names, out, log}) std::remove(p.c_str());
  };
  std::string cmd = mrbc_ + mrbc_position_flags + " -o " + quote(rite) + " " + quote(rb) + " > " + quote(log) + " 2>&1";
  int st = std::system(cmd.c_str());
  if (st != 0) {
    std::string msg;
    read_file(log, &msg);
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
    // the message names the temporary file: name the source as the caller does
    for (std::size_t p; (p = msg.find(rb)) != std::string::npos;) msg.replace(p, rb.size(), req.filename);
    *err = msg.empty() ? "mrbc failed" : msg;
    // a parse failure (mrbc_rb's "parse error", mrbc's "syntax error"), else a construct mrbc_rb does not compile
    *syntax_error = msg.find("parse error") != std::string::npos || msg.find("syntax error") != std::string::npos;
    cleanup();
    return false;
  }
  cmd = quote(lower_) + interpreted_flags + position_flags + record_flags + " --module=" + std::to_string(req.method_base) + "," + std::to_string(req.block_base) +
        " --native-methods=" + quote(names) + " " + quote(rite) + " > " + quote(out) + " 2> " + quote(log);
  st = std::system(cmd.c_str());
  if (st != 0 || !read_file(out, ir)) {
    std::string msg;
    read_file(log, &msg);
    while (!msg.empty() && msg.back() == '\n') msg.pop_back();
    *err = msg.empty() ? "mrbbc_lower failed" : msg;
    cleanup();
    return false;
  }
  cleanup();
  if (*position_flags != '\0') {
    // the positions name the source as the caller does, not the temporary file it was compiled from
    std::string name;
    for (const char ch : req.filename) {
      if (ch == '"' || ch == '\\') name += '\\';
      name += ch;
    }
    for (std::size_t p = 0; (p = ir->find(rb, p)) != std::string::npos; p += name.size()) ir->replace(p, rb.size(), name);
  }
  if (!entry.empty()) {
    // renamed into place, so a reader sees a whole entry or none; a failed write only loses the cache
    const std::string part_path = entry + "." + std::to_string(getpid());
    std::ofstream f(part_path, std::ios::binary);
    f << *ir;
    f.close();
    if (!f || std::rename(part_path.c_str(), entry.c_str()) != 0) std::remove(part_path.c_str());
  }
  return true;
}

// ---- the World ----

World::World(Compiler* compiler) : compiler_(compiler) {
  g_world = this;
  mrbbc_set_module_hook(module_hook);
}

World::~World() {
  if (g_world == this) {
    g_world = nullptr;
    mrbbc_set_module_hook(nullptr);
  }
}

World* World::current() { return g_world; }

CompileRequest World::next_request(const std::string& source, const std::string& filename) const {
  CompileRequest r;
  r.source = source;
  r.filename = filename;
  r.method_base = method_base_;
  r.block_base = block_base_;
  std::set<std::string> names;
  mrbbc_each_method_name([](const char* n, void* d) { static_cast<std::set<std::string>*>(d)->insert(n); }, &names);
  r.extern_names.assign(names.begin(), names.end());
  return r;
}

bool World::eval(const std::string& source, MV* ret, RunError* err, const std::string& filename) {
  if (!compiler_) {
    if (err) *err = RunError{"ScriptError", "nfcast-rb: the World has no compiler", false, true};
    return false;
  }
  CompileRequest req = next_request(source, filename);
  // the key of the request: the source, then the external names (a different set may lower the sends differently)
  std::string key = source;
  key += '\0';
  for (const std::string& n : req.extern_names) {
    key += n;
    key += '\n';
  }
  auto seen = evaluated_.find(key);
  if (seen != evaluated_.end()) return run(mods_[seen->second].entry, ret, err);
  std::string ir, msg;
  bool syntax = false;
  if (!compiler_->compile(req, &ir, &msg, &syntax)) {
    if (err) *err = RunError{syntax ? "SyntaxError" : "ScriptError", msg, syntax, true};
    return false;
  }
  const std::size_t index = mods_.size();
  const bool ok = load_ir(ir, ret, err);
  if (mods_.size() > index) evaluated_.emplace(std::move(key), index);
  return ok;
}

bool World::load_ir(const std::string& ir, MV* ret, RunError* err) {
  std::string msg;
  Module* m = load(ir, &msg);
  if (!m) {
    if (err) *err = RunError{"ScriptError", "nfcast-rb: " + msg, false, true};
    return false;
  }
  Entry e;
  e.m = m;
  e.mlo = method_base_;
  e.mhi = end_of(m, "mrb_m", method_base_);
  e.blo = block_base_;
  e.bhi = end_of(m, "mrb_b", block_base_);
  e.user_call = function_address(m, "mrbbc_user_call");
  e.user_call_kw = function_address(m, "mrbbc_user_call_kw");
  e.user_yield = function_address(m, "mrbbc_user_yield");
  e.entry = function_address(m, "mrb_irep_0");
  if (!e.user_call || !e.user_yield || !e.entry) {
    if (err) *err = RunError{"ScriptError", "nfcast-rb: not a module (no mrb_irep_0, mrbbc_user_call or mrbbc_user_yield)", false, true};
    return false;
  }
  if (e.mhi > MRBBC_NATIVE_ID_BASE) {
    if (err) *err = RunError{"ScriptError", "nfcast-rb: the modules have more methods than the runtime numbers", false, true};
    return false;
  }
  mods_.push_back(e);
  method_base_ = e.mhi;
  block_base_ = e.bhi;
  tier(m, ir);
  return run(e.entry, ret, err);
}

bool World::run(void* entry, MV* ret, RunError* err) {
  MrbbcCallError e;
  std::memset(&e, 0, sizeof e);
  const int st = mrbbc_run_status(reinterpret_cast<Entry0>(entry), ret, &e);
  if (st == MRBBC_RUN_OK) return true;
  error_from(e, err);
  return false;
}

const World::Entry* World::by_method(int id) const {
  for (const Entry& e : mods_)
    if (id >= e.mlo && id < e.mhi) return &e;
  return nullptr;
}

const World::Entry* World::by_block(long id) const {
  for (const Entry& e : mods_)
    if (id >= e.blo && id < e.bhi) return &e;
  return nullptr;
}

bool World::adopt(const Compiled& c, MV* ret, RunError* err) {
  Entry e;
  e.m = nullptr;  // no interpreted module behind it
  e.mlo = method_base_;
  e.mhi = method_base_ + c.methods;
  e.blo = block_base_;
  e.bhi = block_base_ + c.blocks;
  e.user_call = reinterpret_cast<void*>(c.user_call);
  e.user_call_kw = reinterpret_cast<void*>(c.user_call_kw);
  e.user_yield = reinterpret_cast<void*>(c.user_yield);
  e.entry = reinterpret_cast<void*>(c.entry);
  if (e.mhi > MRBBC_NATIVE_ID_BASE) {
    if (err) *err = RunError{"ScriptError", "nfcast-rb: the modules have more methods than the runtime numbers", false, true};
    return false;
  }
  mods_.push_back(e);
  method_base_ = e.mhi;
  block_base_ = e.bhi;
  return run(e.entry, ret, err);
}

// ---- WORLD_TIER ----

struct World::Tiered {
  World* world = nullptr;
  Module* m = nullptr;
  nfcast_rb_tier::Tier t;
  bool compiled = false;
  std::time_t since = 0;  // when its background compile started
  // Its background compile has ended: the object is there, or the temporary IR the compile removes at its end is gone
  // (after a moment for the detached process to write it).
  bool ended() const {
    return access(t.so.c_str(), R_OK) == 0 ||
           (std::time(nullptr) - since > 5 && access((t.tmp + ".ir").c_str(), F_OK) != 0);
  }
};

namespace {

// the file the runtime is in, which a compiled module calls: the host executable or a shared library of the World
std::string runtime_file() {
  Dl_info info;
  if (dladdr(reinterpret_cast<void*>(&mrbbc_run_status), &info) != 0 && info.dli_fname && std::strchr(info.dli_fname, '/'))
    return info.dli_fname;
  return "/proc/self/exe";
}

template <class T>
bool switch_module(T& s) {
  std::string err;
  s.compiled = use_compiled(s.m, s.t.so, &err);
  if (nfcast_rb_tier::verbose())
    std::fprintf(stderr, "nfcast-rb: %s %s%s%s\n", s.compiled ? "running compiled" : "interpreting", s.t.so.c_str(),
                 s.compiled ? "" : ": ", err.c_str());
  return s.compiled;
}

}  // namespace

std::size_t World::compiled_modules() const {
  std::size_t n = 0;
  for (const auto& s : tiered_) n += s->compiled ? 1 : 0;
  return n;
}

void World::tier(Module* m, const std::string& ir) {
  const std::string mode = nfcast_rb_tier::env_or("NFCAST_RB_WORLD_TIER", "off");
  if (mode != "background" && mode != "sync") return;
  auto s = std::make_shared<Tiered>();
  s->world = this;
  s->m = m;
  if (!nfcast_rb_tier::tier_setup(s->t, ir, runtime_file())) return;
  tiered_.push_back(s);
  if (access(s->t.so.c_str(), R_OK) == 0) {
    switch_module(*s);
  } else if (mode == "sync") {
    if (nfcast_rb_tier::compile_sync(s->t)) switch_module(*s);
  } else {
    // the hook outlives no module: s is kept by tiered_ as long as the World
    set_call_hook(m, 256, [](Module* mod, void* data) {
      Tiered& h = *static_cast<Tiered*>(data);
      if (!h.t.started) {
        const Stats n = stats(mod);
        if (n.interpreted_calls + n.back_edges < h.t.after) return;
        // one compile at a time: a game can heat many modules at once, and each compile takes a core and much memory
        if (h.world->compiling_ && !h.world->compiling_->ended()) return;
        h.t.started = true;
        h.since = std::time(nullptr);
        nfcast_rb_tier::compile_detached(h.t);
        for (const auto& one : h.world->tiered_)
          if (one.get() == &h) h.world->compiling_ = one;
      } else if (access(h.t.so.c_str(), R_OK) == 0) {
        set_call_hook(mod, 0, nullptr, nullptr);
        switch_module(h);
      }
    }, s.get());
  }
}

void World::user_call(int id, MV* ret, MV* argv, MV* blk, long argc, long kw) {
  if (id >= MRBBC_NATIVE_ID_BASE) {
    mrbbc_native_user_call_kw(id, ret, argv, blk, argc, kw);
    return;
  }
  const Entry* e = by_method(id);
  if (!e) mrbbc_raise("NotImplementedError", "nfcast-rb: a method number no loaded module has");
  if (kw != 0 && e->user_call_kw) {
    reinterpret_cast<UserCallKw>(e->user_call_kw)(id, ret, argv, blk, argc, kw);
    return;
  }
  // a module without the keyword dispatcher takes a keyword hash as the last positional argument
  reinterpret_cast<UserCall>(e->user_call)(id, ret, argv, blk, argc + (kw == 1 ? 1 : 0));
}

void World::user_yield(MV* ret, const MV* blk, MV* argv, long argc) {
  const Entry* e = by_block(mrbbc_blk_id(blk));
  if (!e) mrbbc_raise("NotImplementedError", "nfcast-rb: a block number no loaded module has");
  reinterpret_cast<UserYield>(e->user_yield)(ret, blk, argv, argc);
}

bool World::load_prelude(RunError* err) {
  if (prelude_) return true;
  prelude_ = true;
  MV r;
  return eval(kPrelude, &r, err, "(nfcast-rb prelude)");
}

void World::send(const MV& recv, const char* name, long argc, const MV* args, const MV* blk, MV* ret) {
  // the vectors are rooted in a frame of the collector while the call runs: roots[0] the block (nil for none), roots[1] the
  // result, roots[2] main, roots[3] the receiver, roots[4..] the arguments
  const long n = argc + 5;
  MV* roots = static_cast<MV*>(alloca(sizeof(MV) * static_cast<std::size_t>(n)));
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, roots, n);
  if (blk) roots[0] = *blk;
  MV* vec = roots + 3;  // self, then the arguments
  vec[0] = recv;
  for (long i = 0; i < argc; ++i) vec[1 + i] = args[i];
  int id = mrbbc_find_any(&vec[0], name, argc, 0);
  if (id >= 0) {
    user_call(id, &roots[1], vec, &roots[0], argc, 0);
  } else if (std::strcmp(name, "call") == 0 && mrbbc_tag(&vec[0]) == MRBBC_BLK && !blk) {
    // a block value's call runs the block (argv[0] is the slot of the block's self)
    MV b = vec[0];
    mrbbc_yield(&roots[1], &b, vec, argc);
  } else {
    // a builtin: the prelude's send of the name, __nfcast_send<argc>(recv, :name, args...) called on main
    const bool with_blk = blk != nullptr;
    if (argc > (with_blk ? 1 : 3))
      mrbbc_raise("NotImplementedError", "nfcast-rb: a builtin called from C with this many arguments");
    if (!prelude_) {
      RunError err;
      if (!load_prelude(&err)) mrbbc_raise("NotImplementedError", ("nfcast-rb: the prelude: " + err.message).c_str());
    }
    char pname[160];
    MV* pv = roots + 2;
    if (argc <= 1 && !with_blk && std::strlen(name) < 100) {
      // a builtin the prelude calls by its name: __nfcast_m_<name>(recv) or __nfcast_m1_<name>(recv, arg) on main
      std::snprintf(pname, sizeof pname, argc == 0 ? "__nfcast_m_%s" : "__nfcast_m1_%s", name);
      mrbbc_main_object(&pv[0]);
      id = mrbbc_find_any(&pv[0], pname, argc + 1, 0);
      if (id >= 0) {
        user_call(id, &roots[1], pv, &roots[0], argc + 1, 0);
        *ret = roots[1];
        mrbbc_gc_leave(&frame);
        return;
      }
    }
    std::snprintf(pname, sizeof pname, "__nfcast_send%s%ld", with_blk ? "b" : "", argc);  // main, the receiver (vec[0]), the name's Symbol, the arguments (vec[1..], moved up by one)
    for (long i = argc; i >= 1; --i) pv[2 + i] = pv[1 + i];
    mrbbc_sym(&pv[2], name);
    mrbbc_main_object(&pv[0]);
    id = mrbbc_find_any(&pv[0], pname, argc + 2, 0);
    if (id < 0) mrbbc_raise("NotImplementedError", "nfcast-rb: no prelude to call a builtin from C");
    user_call(id, &roots[1], pv, &roots[0], argc + 2, 0);
  }
  *ret = roots[1];
  mrbbc_gc_leave(&frame);
}

namespace {
struct SendJob {
  World* w;
  const MV* recv;
  const char* name;
  const MV* args;
  long argc;
  const MV* blk;
  MV* ret;
};
void send_body(void* p) {
  SendJob* j = static_cast<SendJob*>(p);
  j->w->send(*j->recv, j->name, j->argc, j->args, j->blk, j->ret);
}
}  // namespace

bool World::call(const MV& recv, const std::string& name, const std::vector<MV>& argv, const MV* blk, MV* ret,
                 RunError* err) {
  SendJob j{this, &recv, name.c_str(), argv.data(), static_cast<long>(argv.size()), blk, ret};
  MrbbcCallError e;
  std::memset(&e, 0, sizeof e);
  if (mrbbc_protect(send_body, &j, &e)) return true;
  error_from(e, err);
  if (ret) std::memset(static_cast<void*>(ret), 0, sizeof *ret);
  return false;
}

}  // namespace nfcast_rb

// The runtime's calls into the program: the module that has the number runs it.
extern "C" void mrbbc_user_call(int id, MV* ret, MV* argv, MV* blk, long argc) {
  if (!nfcast_rb::g_world) mrbbc_raise("NotImplementedError", "nfcast-rb: no World");
  nfcast_rb::g_world->user_call(id, ret, argv, blk, argc, 0);
}
extern "C" void mrbbc_user_call_kw(int id, MV* ret, MV* argv, MV* blk, long argc, long kw) {
  if (!nfcast_rb::g_world) mrbbc_raise("NotImplementedError", "nfcast-rb: no World");
  nfcast_rb::g_world->user_call(id, ret, argv, blk, argc, kw);
}
extern "C" void mrbbc_user_yield(MV* ret, const MV* blk, MV* argv, long argc) {
  if (!nfcast_rb::g_world) mrbbc_raise("NotImplementedError", "nfcast-rb: no World");
  nfcast_rb::g_world->user_yield(ret, blk, argv, argc);
}

