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
#include <cstring>
#include <numeric>
#include <system_error>
#include <thread>

#include "alloc.h"
#include "ir.h"
#include "../qbe-as/qbe-as.h"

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

constexpr const char *targets[] = {"amd64_sysv", "amd64_apple", "amd64_win", "i386", "i386_regparm3", "arm64", "arm64_apple", "rv64", "rv32", "rv32i", "rv32f", "rv32d", "csky", "csky_fpu", "mips_psp"};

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
        "  --obj, -c    assemble directly to an object file in process\n"
        "  -t TARGET    one of:", f);
  for (const char *t : targets) fprintf(f, " %s%s", t, std::string(t) == host_target() ? " (default)" : "");
  fputs("\n  -p           position independent, for a shared object\n"
        "  -A           the address of a symbol is an immediate\n"
        "  -G KIND      a stack guard: strong (functions with memory on the stack), all\n"
        "  -N           null checks are left to the processor\n"
        "  -S           no tail calls\n"
        "  -U           no unwind tables, but for functions with exception tables\n"
        "  -V           vectorize loops; -F: also sums of floats\n"
        "  -Y           with -V: vectors of 32 bytes (AVX2)\n"
        "  -Yd          with -V: those only where __pathb_avx2 is not 0 when the loop is entered (x86-64 ELF);\n"
        "               riscv64: the V extension's, where __pathb_rvv is not 0\n"
        "               (arm64 Linux: -V is Advanced SIMD, which needs no test)\n"
        "  -Yz          with -V: and of 64 bytes for 64-bit lanes (AVX-512 DQ and VL)\n"
        "  -Yw          with -V: and for all lanes of the loops that can have them (AVX-512 BW too)\n"
        "  -R           with -V: say which loops are vectorized, and why the others are not\n"
        "  -M           fmin, fmax and sqrt are the C library's; -Me: and nothing reads errno\n"
        "  -z           optimize for code size\n"
        "  --unroll=N   the scalar pointer-end unroll, a power of two 2..16 (default: 4)\n"
        "  --no-unroll  no scalar unroll\n"
        "  --no-schedule  no instruction scheduling\n"
        "  -f           each function in a section of its own (ELF)\n"
        "  -B           no endbr64 at the start of a function\n"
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

struct TopItem {
  bool is_func = false;
  std::string_view text;
};

// Fast top-level scanner: splits the IL into non-function items (type/data/dbgfile) and function byte slices.
// Returns false on any unexpected top-level token so the caller falls back to the sequential parser.
bool scan_items(std::string_view t, std::vector<TopItem> &out) {
  const char *p = t.data(), *const e = p + t.size();
  auto quoted = [&] {
    for (p++; p < e && *p != '"'; p++)
      if (*p == '\\') p++;
    p = p < e ? p + 1 : e;
  };
  auto comment = [&] {
    p = (const char *)memchr(p, '\n', (size_t)(e - p));
    if (!p) p = e;
  };
  auto blanks = [&] {
    for (; p < e; p++)
      if (*p == '#') {
        if (comment(), p == e) return;
      } else if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
        return;
  };
  auto word = [&] {
    const char *b = p;
    while (p < e && (unsigned char)*p > ' ' && *p != '"' && *p != '(' && *p != '=' && *p != '{' && *p != ',') p++;
    return std::string_view(b, (size_t)(p - b));
  };
  for (;;) {
    blanks();
    if (p >= e) return true;
    const char *at = p;
    bool is_func = false;
    bool is_dbgfile = false;
    for (;;) {
      blanks();
      if (p < e && *p == '"') {
        quoted();
        continue;
      }
      std::string_view w = word();
      if (w == "function") {
        is_func = true;
        break;
      } else if (w == "data" || w == "type") {
        break;
      } else if (w == "export" || w == "thread" || w == "common" || w == "section") {
        continue;
      } else if (w == "dbgfile") {
        blanks();
        if (p < e && *p == '"') quoted();
        is_dbgfile = true;
        break;
      } else {
        return false;
      }
    }
    if (!is_dbgfile) {
      int depth = 0;
      bool saw_brace = false;
      while (p < e) {
        char c = *p;
        if (c == '"') {
          quoted();
          continue;
        }
        if (c == '#') {
          comment();
          continue;
        }
        p++;
        if (c == '{') {
          depth++;
          saw_brace = true;
        } else if (c == '}') {
          depth--;
          if (saw_brace && depth <= 0) break;
        }
      }
      if (!saw_brace || depth != 0) return false;
    }
    out.push_back({is_func, {at, (size_t)(p - at)}});
  }
}

struct Job {
  std::string_view text;
  int dbg_file = 0;
  int worker_id = 0;
  Fn fn;
  std::string name;
  const char *fn_pos = nullptr;
  Pool pool;
  MFn mf;
  size_t known = 0;   // Module::known
  int label_base = 0;
  std::string code;
  std::vector<std::string> refs;
  bool failed = false;
  Error err{""};
};

template <class F>
void run_parallel(int threads, size_t n, F &&body) {
  std::atomic<size_t> next{0};
  int workers = (int)std::min<size_t>((size_t)threads, n);
  if (workers <= 1) {
    for (size_t k = 0; k < n; k++) body(0, k);
    return;
  }
  auto worker = [&](int wid) {
    Heap heap;
    for (size_t k; (k = next.fetch_add(1, std::memory_order_relaxed)) < n;) body(wid, k);
  };
  std::vector<std::thread> ts;
  ts.reserve((size_t)(workers - 1));
  try {
    for (int wid = 1; wid < workers; wid++) ts.emplace_back(worker, wid);
  } catch (const std::system_error &) {
  }
  for (size_t k; (k = next.fetch_add(1, std::memory_order_relaxed)) < n;) body(0, k);
  for (std::thread &t : ts) t.join();
}

bool target(const std::string &t, Options &o) {
  bool known = false;
  for (const char *x : targets) known = known || t == x;
  o.apple = t == "arm64_apple" || t == "amd64_apple";
  o.mips = t == "mips_psp";
  o.nomul = t == "rv32i";
  o.flen = t == "rv32f" ? 32 : t == "rv32d" ? 64 : 0;
  o.rv32 = t == "rv32" || o.nomul || o.flen;
  o.arch = t == "arm64" || t == "arm64_apple" ? A64 : t == "rv64" || o.rv32 ? R64 : t.compare(0, 4, "csky") == 0 ? CK : o.mips ? MP : X64;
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
  std::string tname = host_target();
  target(tname, m.opt);
  bool code16 = false;
  bool emit_obj = false;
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
      tname = v;
    } else if (a == "--obj" || a == "-c") emit_obj = true; else if (a.compare(0, 2, "-G") == 0 && value(v)) {
      if (v != "strong" && v != "all") return fprintf(stderr, "pathb-cg: unknown option -G %s\n", v.c_str()), 1;
      m.opt.guard = v == "all" ? 2 : 1;
    } else if (a.compare(0, 2, "-j") == 0 && value(v)) {
      threads = atoi(v.c_str());
      if (threads < 1) return fprintf(stderr, "pathb-cg: invalid thread count '%s'\n", v.c_str()), 1;
    } else if (a.compare(0, 9, "--unroll=") == 0) {
      const char *v = a.c_str() + 9;
      char *end = nullptr;
      long n = strtol(v, &end, 10);
      if (*end != '\0' || n < 2 || n > 16 || (n & (n - 1)) != 0)
        return fprintf(stderr, "pathb-cg: --unroll needs a power of two 2..16\n"), 1;
      m.opt.unroll = (int)n;
    } else if (a == "--no-unroll") m.opt.unroll = 0;
    else if (a == "--no-schedule") m.opt.schedule = false;
    else if (a == "-h") return usage(stdout), 0;
    else if (a == "-U") m.opt.unwind = false;
    else if (a == "-p") m.opt.pic = true;
    else if (a == "-V") m.opt.vec = true;
    else if (a == "-Y") m.opt.avx = true;
    else if (a == "-Yd") m.opt.dispatch = true;
    else if (a == "-Yq") m.opt.avx = m.opt.avx512 = true;
    else if (a == "-Yz") m.opt.avx = m.opt.avx512 = m.opt.zmm = true;
    else if (a == "-Yw") m.opt.avx = m.opt.avx512 = m.opt.zmm = m.opt.zmmbw = true;
    else if (a == "-F") m.opt.assoc = true;
    else if (a == "-M" || a == "-Me") m.opt.math = true, m.opt.noerrno = m.opt.noerrno || a.size() > 2;
    else if (a == "-z") m.opt.optsize = true;
    else if (a == "--fma") m.opt.fma = true;
    else if (a == "-f") m.opt.fnsec = true;
    else if (a == "-B") m.opt.nocet = true;
    else if (a == "-R") m.opt.report = true;
    else if (a == "-C") ;   // (no cost model for QBE's vectorizer)
    else if (a == "-n") m.opt.nofp = true;
    else if (a == "-A") m.opt.abs = true;
    else if (a == "-S") m.opt.nosib = true;
    else if (a == "-m16") code16 = true;   // (real mode: gas adds the size prefixes)
    else if (a == "-N") m.opt.faults = true;
    else return fprintf(stderr, "pathb-cg: unknown option %s\n", a.c_str()), usage(stderr), 1;
  }
  m.opt.code16 = code16;
  if (code16 && !m.opt.ia32) return fputs("pathb-cg: -m16 needs an i386 target\n", stderr), 1;
  if (emit_obj && (m.opt.csky || m.opt.mips))
    return fprintf(stderr, "pathb-cg: --obj is not supported for target '%s'\n", tname.c_str()), 1;
  // (-Y says that every processor has them: nothing is left to test)
  m.opt.dispatch = m.opt.dispatch && m.opt.vec && !m.opt.avx &&
                   ((m.opt.arch == X64 && !m.opt.ia32 && !m.opt.apple && !m.opt.win) || (m.opt.arch == R64 && !m.opt.rv32));
  m.opt.avx = m.opt.avx && (m.opt.arch == X64 || (m.opt.arch == R64 && !m.opt.rv32));
  m.opt.avx512 = m.opt.avx && m.opt.avx512 && m.opt.arch == X64;
  m.opt.zmm = m.opt.zmm && m.opt.avx512;
  m.opt.zmmbw = m.opt.zmmbw && m.opt.zmm;
  m.opt.rvv = m.opt.avx && m.opt.arch == R64;
  m.opt.neon = m.opt.vec && m.opt.arch == A64 && !m.opt.apple;   // (Linux: what the tests run)
  if (m.opt.arch != X64) m.opt.vec = m.opt.vec && (m.opt.rvv || m.opt.dispatch || m.opt.neon), m.opt.abs = false;   // (riscv64 -Yd: the loops only, each behind its test)
  if (m.opt.apple || m.opt.win) m.opt.guard = 0, m.opt.pic = false;   // (as QBE: no guard; what is elsewhere says so itself)
  if (m.opt.csky || m.opt.mips || m.opt.rv32) m.opt.guard = 0, m.opt.pic = m.opt.assoc = false, m.opt.nosib = true, m.opt.nofp = false;   // (as QBE's)
  if (m.opt.ia32) m.opt.guard = 0, m.opt.pic = m.opt.vec = m.opt.unwind = false, m.opt.nofp = m.opt.abs = true;   // (as QBE's code)
  std::string in;
  if (files.empty()) files.push_back({"-", 0});
  for (File &f : files) {
    f.from = in.size();
    int fd = f.name == "-" ? 0 : open(f.name.c_str(), O_RDONLY);
    if (fd < 0 || !readall(fd, in)) return fprintf(stderr, "pathb-cg: cannot read '%s'\n", f.name.c_str()), 1;
    if (fd) close(fd);
  }
  std::string tail_asm;
  static const char tail_mark[] = "\n# pathb-cg-asm-tail\n";
  if (size_t pos = in.find(tail_mark); pos != std::string::npos) {
    tail_asm = in.substr(pos + sizeof(tail_mark) - 1);
    in.resize(pos + 1);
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
  bool use_par = threads > 1 && in.size() >= par_min_bytes;
  std::vector<TopItem> items;
  if (use_par && !scan_items(in, items)) use_par = false;
  size_t nfuncs = 0;
  if (use_par)
    for (const TopItem &it : items) nfuncs += it.is_func;
  if (nfuncs < 4) use_par = false;
  try {
    if (!use_par) {
      for (Fn f; next_function(m, src, data, f);) {
        name = f.name;
        build_cfg(f);
        make_ssa(f);
        vector_values(m, f);
        promote(f, m.opt.ptr());
        if (m.opt.csky || m.opt.mips || m.opt.rv32) soften(m, f);
        if (m.opt.words()) split_longs(m, f);
        optimize(m, f);
        if (m.opt.nomul) libmul(m, f);
        MFn mf = select(m, f, pool);
        vectors = vectors || mf.vector;
        allocate(mf);
        emit(m, mf, code, labels, refs);
        name.clear();
      }
    } else {
      std::vector<Job> jobs;
      jobs.reserve(nfuncs);
      for (const TopItem &it : items) {
        if (it.is_func) {
          Job j;
          j.text = it.text;
          j.dbg_file = src.file;
          j.known = m.symsize.size();
          jobs.push_back(std::move(j));
        } else {
          Input piece;
          piece.text = it.text;
          piece.file = src.file;
          piece.files = std::move(src.files);
          Fn unused;
          next_function(m, piece, data, unused);
          src.file = piece.file;
          src.files = std::move(piece.files);
        }
      }
      const size_t n = jobs.size();
      const int workers = (int)std::min<size_t>((size_t)threads, n);
      std::vector<Module> wmods((size_t)workers);
      for (Module &wm : wmods) {
        wm.opt = m.opt;
        wm.types = m.types;
      }
      std::vector<size_t> order(n);
      std::iota(order.begin(), order.end(), 0);
      std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return jobs[a].text.size() > jobs[b].text.size(); });
      run_parallel(workers, n, [&](int wid, size_t idx) {
        Job &j = jobs[order[idx]];
        j.worker_id = wid;
        Module &wm = wmods[(size_t)wid];
        wm.sizes = &m.symsize, wm.known = j.known;
        Input slice;
        slice.text = j.text;
        slice.file = j.dbg_file;
        std::string dummy_data;
        try {
          if (!next_function(wm, slice, dummy_data, j.fn)) return;
          j.name = j.fn.name;
          j.fn_pos = slice.fn;
          build_cfg(j.fn);
          make_ssa(j.fn);
          vector_values(wm, j.fn);
          promote(j.fn, wm.opt.ptr());
          if (wm.opt.csky || wm.opt.mips || wm.opt.rv32) soften(wm, j.fn);
          if (wm.opt.words()) split_longs(wm, j.fn);
          optimize(wm, j.fn);
          if (wm.opt.nomul) libmul(wm, j.fn);
          j.mf = select(wm, j.fn, j.pool);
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
      run_parallel(workers, n, [&](int, size_t idx) {
        Job &j = jobs[order[idx]];
        int lbl = j.label_base;
        try {
          emit(wmods[(size_t)j.worker_id], j.mf, j.code, lbl, j.refs);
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
  // -Yd: a definition of its own, 0, for a program without a runtime that has one (the runtime's is strong)
  if (m.opt.dispatch) {
    const std::string n = m.opt.arch == R64 ? "__pathb_rvv" : "__pathb_avx2";
    code += "\t.weak " + n + "\n\t.bss\n\t.p2align 2\n\t.type " + n + ", @object\n\t.size " + n + ", 4\n" + n + ":\n\t.zero 4\n\t.text\n";
  }
  out += data;
  out += code;
  if (!m.opt.apple && !m.opt.win) out += ".section .note.GNU-stack,\"\",@progbits\n";
  if (!tail_asm.empty()) out += tail_asm;
  if (emit_obj) {
    Asm as;
    as.rvc = true;
    as.input = files[0].name;
    if (m.opt.ia32) as.arch = ::Arch::I386;
    else if (m.opt.arch == A64) as.arch = ::Arch::ARM64;
    else if (m.opt.rv32) as.arch = ::Arch::RISCV32, as.rvc = false, as.float_abi = m.opt.flen == 64 ? 4 : m.opt.flen ? 2 : 0;   // (no compressed instructions)
    else if (m.opt.arch == R64) as.arch = ::Arch::RISCV64;
    else as.arch = ::Arch::X86_64;
    if (m.opt.win) as.format = Format::COFF;
    else if (m.opt.apple) as.format = Format::MACHO;
    else as.format = Format::ELF;
    std::string obj;
    if (!as.assemble(out, obj)) {
      fprintf(stderr, "%s\n", obj.c_str());
      return 3;
    }
    out = std::move(obj);
  }
  int fd = outfile == "-" ? 1 : open(outfile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0 || !writeall(fd, out)) return fprintf(stderr, "pathb-cg: cannot write '%s'\n", outfile.c_str()), 1;
  return 0;
}
