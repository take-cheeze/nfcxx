// pathb-cg: takes the place of the qbe command (docs/notes/pathb-cg.md). It reads the same IL and writes the same kind of
// assembly text.
//
//   pathb-cg [OPTIONS] [-o FILE] {FILE, -}
//
// Input that is not the IL ends it with status 1 and a message with the line.
#include <fcntl.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <system_error>
#include <thread>

#include "alloc.h"
#include "ir.h"

using namespace cg;

namespace {

bool readall(int fd, std::string &s) {
  char buf[1 << 16];
  for (;;) {
    ssize_t n = read(fd, buf, sizeof buf);
    if (n < 0) return false;
    if (n == 0) return true;
    s.append(buf, (size_t)n);
  }
}
bool writeall(int fd, const std::string &s) {
  for (size_t i = 0; i < s.size();) {
    ssize_t n = write(fd, s.data() + i, s.size() - i);
    if (n <= 0) return false;
    i += (size_t)n;
  }
  return true;
}

constexpr const char *targets[] = {"amd64_sysv", "amd64_apple", "amd64_win", "i386", "i386_regparm3", "arm64", "arm64_apple", "rv64", "csky", "csky_fpu", "mips_psp"};

// QBE's name for this host, the target without -t.
const char *host_target() {
#if defined __APPLE__ && defined __aarch64__
  return "arm64_apple";
#elif defined __APPLE__
  return "amd64_apple";
#elif defined __aarch64__
  return "arm64";
#elif defined __riscv
  return "rv64";
#else
  return "amd64_sysv";
#endif
}

void usage(FILE *f) {
  fputs("pathb-cg [OPTIONS] {FILE, -}\n"
        "  -h           this help\n"
        "  -o FILE      the output, instead of the standard one\n"
        "  -t TARGET    one of:", f);
  for (const char *t : targets) fprintf(f, " %s%s", t, std::string(t) == host_target() ? " (default)" : "");
  fputs("\n  -p           position independent, for a shared object\n"
        "  -A           the address of a symbol is an immediate\n"
        "  -G KIND      a stack guard: strong (functions with memory on the stack), all\n"
        "  -N           null checks are left to the processor\n"
        "  -S           no tail calls\n"
        "  -U           no unwind tables, but for functions with exception tables\n"
        "  -V           vectorize loops; -F: also sums of floats\n"
        "  -z           optimize for code size\n"
        "  -j N         worker threads for large inputs (default: auto, up to 8)\n"
        "  -m16         i386 code for real mode\n"
        "  -n           no floating-point registers in integer code\n", f);
}

int processors() {
#if defined __APPLE__
  return (int)std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
#else
  cpu_set_t s;
  return sched_getaffinity(0, sizeof s, &s) ? 1 : CPU_COUNT(&s);
#endif
}

struct Job {
  Fn fn;
  std::string name;
  const char *fn_pos = nullptr;
  size_t work = 0;
  Pool pool;
  MFn mf;
  int label_base = 0;
  std::string code;
  std::vector<std::string> refs;
  bool failed = false;
  Error err{""};
};

template <class F>
void run_parallel(int threads, size_t n, F &&body) {
  std::atomic<size_t> next{0};
  auto worker = [&]() {
    Heap heap;
    for (size_t k; (k = next.fetch_add(1, std::memory_order_relaxed)) < n;) body(k);
  };
  int workers = (int)std::min<size_t>((size_t)threads, n);
  if (workers <= 1) {
    for (size_t k = 0; k < n; k++) body(k);
    return;
  }
  std::vector<std::thread> ts;
  ts.reserve((size_t)(workers - 1));
  try {
    while ((int)ts.size() < workers - 1) ts.emplace_back(worker);
  } catch (const std::system_error &) {
  }
  for (size_t k; (k = next.fetch_add(1, std::memory_order_relaxed)) < n;) body(k);
  for (std::thread &t : ts) t.join();
}

bool target(const std::string &t, Options &o) {
  bool known = false;
  for (const char *x : targets) known = known || t == x;
  o.apple = t == "arm64_apple" || t == "amd64_apple";
  o.mips = t == "mips_psp";
  o.arch = t == "arm64" || t == "arm64_apple" ? A64 : t == "rv64" ? R64 : t.compare(0, 4, "csky") == 0 ? CK : o.mips ? MP : X64;
  o.win = t == "amd64_win";
  o.regparm = t == "i386_regparm3";
  o.ia32 = t == "i386" || o.regparm;
  o.hardfp = t == "csky_fpu";
  o.csky = t == "csky" || o.hardfp;
  return known;
}

// The place of an error in the input: its file and line.
struct File {
  std::string name;
  size_t from;
};
std::string place(const std::string &in, const std::vector<File> &files, const char *at) {
  if (!at) return "";
  size_t n = (size_t)(at - in.data()), k = files.size() - 1;
  while (k && files[k].from > n) k--;
  long line = 1;
  for (size_t i = files[k].from; i < n; i++) line += in[i] == '\n';
  return files[k].name + ":" + std::to_string(line) + ": ";
}

}  // namespace

int main(int argc, char **argv) {
  Heap heap;
  signal(SIGPIPE, SIG_IGN);
  std::string outfile = "-";
  std::vector<File> files;
  Module m;
  target(host_target(), m.opt);
  bool code16 = false;
  int threads = 0;
  if (const char *env = getenv("PATHB_CG_THREADS"); env && *env) threads = std::max(1, atoi(env));
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto value = [&](std::string &v) {   // -tX, or -t X
      if (a.size() > 2) v = a.substr(2);
      else if (i + 1 < argc) v = argv[++i];
      else return false;
      return true;
    };
    std::string v;
    if (a == "-" || a[0] != '-') files.push_back({a, 0});
    else if (a.compare(0, 6, "--qbe=") == 0) ;   // (of the time when QBE got what was not compiled here)
    else if (a.compare(0, 2, "-o") == 0 && value(outfile)) ;
    else if (a.compare(0, 2, "-t") == 0 && value(v)) {
      if (v == "?") return puts(host_target()), 0;
      if (!target(v, m.opt)) return fprintf(stderr, "pathb-cg: unknown target '%s'\n", v.c_str()), 1;
    } else if (a.compare(0, 2, "-G") == 0 && value(v)) {
      if (v != "strong" && v != "all") return fprintf(stderr, "pathb-cg: unknown option -G %s\n", v.c_str()), 1;
      m.opt.guard = v == "all" ? 2 : 1;
    } else if (a.compare(0, 2, "-j") == 0 && value(v)) {
      threads = atoi(v.c_str());
      if (threads < 1) return fprintf(stderr, "pathb-cg: invalid thread count '%s'\n", v.c_str()), 1;
    } else if (a == "-h") return usage(stdout), 0;
    else if (a == "-U") m.opt.unwind = false;
    else if (a == "-p") m.opt.pic = true;
    else if (a == "-V") m.opt.vec = true;
    else if (a == "-Y") m.opt.avx = true;
    else if (a == "-F") m.opt.assoc = true;
    else if (a == "-z") m.opt.optsize = true;
    else if (a == "-R" || a == "-C") ;   // (remarks and no cost model for QBE's vectorizer)
    else if (a == "-n") m.opt.nofp = true;
    else if (a == "-A") m.opt.abs = true;
    else if (a == "-S") m.opt.nosib = true;
    else if (a == "-m16") code16 = true;   // (real mode: gas adds the size prefixes)
    else if (a == "-N") m.opt.faults = true;
    else return fprintf(stderr, "pathb-cg: unknown option %s\n", a.c_str()), usage(stderr), 1;
  }
  m.opt.code16 = code16;
  if (code16 && !m.opt.ia32) return fputs("pathb-cg: -m16 needs an i386 target\n", stderr), 1;
  m.opt.avx = m.opt.avx && (m.opt.arch == X64 || m.opt.arch == R64);
  m.opt.rvv = m.opt.avx && m.opt.arch == R64;
  if (m.opt.arch != X64) m.opt.vec = m.opt.vec && m.opt.rvv, m.opt.abs = false;
  if (m.opt.apple || m.opt.win) m.opt.guard = 0, m.opt.pic = false;   // (as QBE: no guard; what is elsewhere says so itself)
  if (m.opt.csky || m.opt.mips) m.opt.guard = 0, m.opt.pic = m.opt.assoc = false, m.opt.nosib = true, m.opt.nofp = false;   // (as QBE's)
  if (m.opt.ia32) m.opt.guard = 0, m.opt.pic = m.opt.vec = m.opt.unwind = false, m.opt.nofp = m.opt.abs = true;   // (as QBE's code)
  std::string in;
  if (files.empty()) files.push_back({"-", 0});
  for (File &f : files) {
    f.from = in.size();
    int fd = f.name == "-" ? 0 : open(f.name.c_str(), O_RDONLY);
    if (fd < 0 || !readall(fd, in)) return fprintf(stderr, "pathb-cg: cannot read '%s'\n", f.name.c_str()), 1;
    if (fd) close(fd);
  }

  std::string code, data;
  std::vector<std::string> refs;
  Pool pool;
  int labels = 0;
  bool vectors = false;   // riscv64: the V extension is used
  Input src;
  src.text = in;
  std::string name;   // of a function that has been read
  constexpr size_t par_min_bytes = 64 << 10;
  if (threads == 0) threads = in.size() >= par_min_bytes ? std::min(processors(), 8) : 1;
  const bool use_par = threads > 1 && in.size() >= par_min_bytes;
  try {
    if (!use_par) {
      for (Fn f; next_function(m, src, data, f);) {
        name = f.name;
        build_cfg(f);
        make_ssa(f);
        promote(f, m.opt.ptr());
        if (m.opt.csky || m.opt.mips) soften(m, f);
        if (m.opt.words()) split_longs(m, f);
        optimize(m, f);
        MFn mf = select(m, f, pool);
        vectors = vectors || mf.vector;
        allocate(mf);
        emit(m, mf, code, labels, refs);
        name.clear();
      }
    } else {
      const bool needs_sym_mut = m.opt.csky || m.opt.mips || m.opt.words();
      std::vector<Job> jobs;
      for (Fn f; next_function(m, src, data, f);) {
        Job j;
        j.name = f.name;
        j.fn_pos = src.fn;
        size_t w = 0;
        for (const Blk &b : f.blk) w += b.ins.size() + 1;
        j.work = w;
        j.fn = std::move(f);
        if (needs_sym_mut) {
          name = j.name;
          build_cfg(j.fn);
          make_ssa(j.fn);
          promote(j.fn, m.opt.ptr());
          if (m.opt.csky || m.opt.mips) soften(m, j.fn);
          if (m.opt.words()) split_longs(m, j.fn);
          name.clear();
        }
        jobs.push_back(std::move(j));
      }
      const size_t n = jobs.size();
      const int workers = n < 4 ? 1 : threads;
      std::vector<size_t> order(n);
      std::iota(order.begin(), order.end(), 0);
      if (workers > 1)
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return jobs[a].work > jobs[b].work; });
      run_parallel(workers, n, [&](size_t idx) {
        Job &j = jobs[order[idx]];
        try {
          if (!needs_sym_mut) {
            build_cfg(j.fn);
            make_ssa(j.fn);
            promote(j.fn, m.opt.ptr());
          }
          optimize(m, j.fn);
          j.mf = select(m, j.fn, j.pool);
          allocate(j.mf);
        } catch (const Error &e) {
          j.failed = true;
          j.err = e;
        }
      });
      for (const Job &j : jobs) {
        if (j.failed) {
          src.fn = j.fn_pos;
          name = j.name;
          throw j.err;
        }
      }
      for (Job &j : jobs) {
        vectors = vectors || j.mf.vector;
        if (!j.pool.v.empty()) {
          std::vector<int32_t> remap(j.pool.v.size());
          for (size_t i = 0; i < j.pool.v.size(); i++)
            remap[i] = pool.get(j.pool.v[i].first, j.pool.v[i].second, j.pool.v[i].high);
          for (MBlk &b : j.mf.blk)
            for (MIns &ins : b.ins)
              if (ins.mem.fcon >= 0) ins.mem.fcon = remap[(size_t)ins.mem.fcon];
        }
        j.label_base = labels;
        labels += (int)j.mf.blk.size();
      }
      run_parallel(workers, n, [&](size_t idx) {
        Job &j = jobs[order[idx]];
        int lbl = j.label_base;
        try {
          emit(m, j.mf, j.code, lbl, j.refs);
        } catch (const Error &e) {
          j.failed = true;
          j.err = e;
        }
      });
      for (const Job &j : jobs) {
        if (j.failed) {
          src.fn = j.fn_pos;
          name = j.name;
          throw j.err;
        }
      }
      size_t total_code = 0;
      for (const Job &j : jobs) total_code += j.code.size();
      code.reserve(total_code);
      for (const Job &j : jobs) {
        code += j.code;
        for (const std::string &r : j.refs)
          if (std::find(refs.begin(), refs.end(), r) == refs.end()) refs.push_back(r);
      }
    }
  } catch (const Error &e) {
    if (e.at || name.empty()) fprintf(stderr, "pathb-cg: %s%s\n", place(in, files, e.at).c_str(), e.why.c_str());
    else fprintf(stderr, "pathb-cg: %s$%s: %s\n", place(in, files, src.fn).c_str(), name.c_str(), e.why.c_str());
    return 1;
  }
  emit_pool(pool, code, m.opt);
  std::string out;
  if (code16) out = ".code16gcc\n";
  if (vectors) out = ".option arch, +v\n";
  for (size_t k = 0; k < src.files.size(); k++) out += ".file " + std::to_string(k + 1) + " " + src.files[k] + "\n";
  for (const std::string &r : refs) emit_ref(r, code, m.opt);
  out += data;
  out += code;
  if (!m.opt.apple && !m.opt.win) out += ".section .note.GNU-stack,\"\",@progbits\n";
  int fd = outfile == "-" ? 1 : open(outfile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0 || !writeall(fd, out)) return fprintf(stderr, "pathb-cg: cannot write '%s'\n", outfile.c_str()), 1;
  return 0;
}
