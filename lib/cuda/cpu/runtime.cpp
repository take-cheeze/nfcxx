// The CUDA runtime API on processors that are not GPUs (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md):
// build/libnfcxx_cudart_cpu.so. The API and its types are lib/vulkan/cuda_runtime.h's, so a host file built for one of the two
// runtimes links with the other.
//
// An image (the device code of one .cu file, embedded as a cubin is) is "NFCXXCK1", the length of a text as 8 bytes, the text
// ("arch NAME", a line) and a shared object that tools/pathb-c-emit's C was compiled to. An image for this processor is loaded
// here; its kernels run on the threads of this process and device memory is the host's.
//
// An image for a Hexagon DSP is an object instead. At the first call that needs the device, the runtime links the objects of all
// images with the DSP's side (build/cuda-hexagon, scripts/setup-cuda-hexagon.sh) into a program, loads it on the Hexagon worker of
// tools/onnx-remote-workers (NFCXX_HEXAGON_WORKER=HOST:PORT) and sends it commands (lib/cuda/cpu/hexagon/skel.c). Device memory is
// the DSP's then: a device pointer is an address there, and only copies read it. Host memory of cudaHostAlloc has a copy on the
// DSP, which a launch brings up to date before it and reads back after it.
//
// Everything is done when its call returns: a launch runs its blocks on the workers and waits for them.
#include "../../vulkan/cuda_runtime.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../../../3rd/onnx-remote-transport/remote_transport.h"
#include "hexagon/hexagon_protocol.h"
#include "nfcxx_kernel.h"

struct nfcxx_vk_stream { int unused; };
struct nfcxx_vk_event { int unused; };
struct nfcxx_vk_library;
struct nfcxx_vk_kernel {
  std::string name;
  const nfc_kernel *k = nullptr;        // on this processor
  nfcxx_vk_library *lib = nullptr;
  // what a launch needs of it (on the DSP: known once the program is there)
  bool known = false;
  uint32_t args_size = 0, shared_size = 0, index = 0;
  std::vector<uint32_t> params;         // offset and size of each
};
struct nfcxx_vk_library {
  void *handle = nullptr;
  int fd = -1;
  const nfc_module *mod = nullptr;
  std::map<std::string, std::unique_ptr<nfcxx_vk_kernel>> kernels;
  // a module of the DSP's program
  bool remote = false;
  uint32_t module = 0;
  std::string object;
  std::map<std::string, std::pair<uint32_t, uint32_t>> vars;   // address and size
};
namespace {
struct Launch {
  nfcxx_vk_kernel *kernel = nullptr;
  dim3 grid, block;
  uint32_t smem = 0;
  std::vector<unsigned char> args;
};
}  // namespace
struct nfcxx_vk_node { Launch launch; };
struct nfcxx_vk_graph { std::vector<std::unique_ptr<nfcxx_vk_node>> nodes; };
struct nfcxx_vk_exec {
  std::vector<Launch> launches;
  std::map<nfcxx_vk_node *, size_t> index;
};

namespace {

struct Ctx;
Ctx *ctx();
// NFCXX_CUDA_NATIVE: files of kernels written by hand, with colons between them (shared objects; objects for the Hexagon target)
std::vector<std::string> native_files() {
  std::vector<std::string> v;
  const char *e = std::getenv("NFCXX_CUDA_NATIVE");
  for (std::string t = e ? e : ""; !t.empty();) {
    const size_t c = t.find(':');
    if (c) v.push_back(t.substr(0, c));
    t = c == std::string::npos ? "" : t.substr(c + 1);
  }
  return v;
}
std::recursive_mutex g_lock;
using Lock = std::lock_guard<std::recursive_mutex>;
cudaError_t g_last = cudaSuccess;
std::atomic<bool> g_ended{false};
int g_trace = [] { const char *t = std::getenv("NFCXX_CPU_TRACE"); return t ? std::atoi(t) : 0; }();
cudaError_t fail(cudaError_t e) {
  if (e != cudaSuccess) {
    Lock g(g_lock);
    g_last = e;
    if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: error %d\n", static_cast<int>(e));
  }
  return e;
}

// The workers: each takes runs of blocks of the launch until none is left.
struct Pool {
  std::vector<std::thread> threads;
  std::mutex m;
  std::condition_variable start, done;
  std::function<void(unsigned)> job;
  uint64_t gen = 0;
  unsigned running = 0;
  bool stop = false;
  explicit Pool(unsigned n) {
    for (unsigned i = 1; i < n; i++)
      threads.emplace_back([this, i] {
        uint64_t seen = 0;
        for (;;) {
          std::unique_lock<std::mutex> l(m);
          start.wait(l, [&] { return stop || gen != seen; });
          if (stop) return;
          seen = gen;
          l.unlock();
          job(i);
          l.lock();
          if (--running == 0) done.notify_all();
        }
      });
  }
  ~Pool() {
    { std::lock_guard<std::mutex> l(m); stop = true; }
    start.notify_all();
    for (auto &t : threads) t.join();
  }
  unsigned size() const { return static_cast<unsigned>(threads.size()) + 1; }
  void run(const std::function<void(unsigned)> &f, unsigned workers) {
    workers = std::min(workers, size());
    if (workers <= 1) { f(0); return; }
    {
      std::lock_guard<std::mutex> l(m);
      job = [&f, workers](unsigned i) { if (i < workers) f(i); };
      running = size() - 1;
      gen++;
    }
    start.notify_all();
    f(0);
    std::unique_lock<std::mutex> l(m);
    done.wait(l, [&] { return running == 0; });
  }
};

struct Ctx {
  std::unique_ptr<Pool> pool;
  std::vector<std::vector<unsigned char>> work;   // a worker's memory for the threads of a block
  std::map<uintptr_t, std::pair<size_t, bool>> buffers;   // address -> (size, of the host)
  size_t used = 0;
  int trace = 0;
  std::map<std::string, std::pair<double, uint64_t>> times;
  std::map<std::string, std::pair<uint64_t, uint64_t>> hand;   // of a kernel written by hand: the blocks it did, and all blocks
  unsigned char *native_mem = nullptr;
  size_t native_mem_size = 0;
  std::map<std::string, const nfc_native *> natives;   // NFCXX_CUDA_NATIVE: kernels written by hand, by the name of the kernel
  void report() const {
    std::vector<std::pair<double, std::string>> v;
    double all = 0;
    for (const auto &t : times) { v.push_back({t.second.first, t.first}); all += t.second.first; }
    std::sort(v.rbegin(), v.rend());
    std::fprintf(stderr, "nfcxx-cpu: %.1f ms in kernels\n", all);
    for (const auto &t : v) {
      std::fprintf(stderr, "  %10.1f ms %8llu launches  %s", t.first, static_cast<unsigned long long>(times.at(t.second).second), t.second.c_str());
      auto h = hand.find(t.second);
      if (h != hand.end()) std::fprintf(stderr, "  (by hand: %llu of %llu blocks)", static_cast<unsigned long long>(h->second.first), static_cast<unsigned long long>(h->second.second));
      std::fputc('\n', stderr);
    }
  }
  Ctx() {
    if (const char *t = std::getenv("NFCXX_CPU_TRACE")) trace = std::atoi(t);
    const char *e = std::getenv("NFCXX_CPU_THREADS");
    unsigned n = e && *e ? static_cast<unsigned>(std::atoi(e)) : std::thread::hardware_concurrency();
    n = std::max(1u, std::min(n, 256u));
    pool = std::make_unique<Pool>(n);
    work.resize(n);
    for (const std::string &f : native_files()) {
      if (f.size() > 2 && f.compare(f.size() - 2, 2, ".o") == 0) continue;   // an object: of the Hexagon target's program
      void *h = dlopen(f.c_str(), RTLD_NOW | RTLD_LOCAL);
      const nfc_native *const *list = h ? static_cast<const nfc_native *const *>(dlsym(h, "nfc_natives")) : nullptr;
      if (!list) { std::fprintf(stderr, "nfcxx: NFCXX_CUDA_NATIVE: %s is not a shared object with NFC_NATIVES (%s)\n", f.c_str(), h ? "no nfc_natives" : dlerror()); continue; }
      for (const nfc_native *x = *list; x && x->name; x++) natives.emplace(x->name, x);
    }
    std::atexit([] { g_ended = true; if (ctx()->trace) ctx()->report(); });   // as the other runtimes: the device is gone when the program ends
  }
  cudaError_t launch(const Launch &l) {
    nfc_launch nl{};
    nl.k = l.kernel->k;
    nl.grid[0] = l.grid.x; nl.grid[1] = l.grid.y; nl.grid[2] = l.grid.z;
    nl.block[0] = l.block.x; nl.block[1] = l.block.y; nl.block[2] = l.block.z;
    nl.args = l.args.data();
    nl.dyn_shared = l.smem;
    nl.vars = l.kernel->lib->mod->vars; nl.nvars = l.kernel->lib->mod->nvars; nl.globals = l.kernel->lib->mod->globals;
    if (!natives.empty()) { auto it = natives.find(l.kernel->name); if (it != natives.end()) nl.native = it->second; }
    if (nl.native && nl.native->vtcm) {   // the memory it asked for: ordinary memory here
      const size_t want = (static_cast<size_t>(nl.native->vtcm) + 0xffff) & ~static_cast<size_t>(0xffff);
      if (native_mem_size < want) { std::free(native_mem); native_mem = static_cast<unsigned char *>(std::aligned_alloc(0x10000, want)); native_mem_size = native_mem ? want : 0; }
      nl.vtcm = native_mem;
      if (!native_mem) nl.native = nullptr;
    }
    if (nl.native && nl.native->begin) nl.native->begin(&nl);
    uint32_t by_hand = 0;
    nl.by_hand = &by_hand;
    const uint64_t blocks = static_cast<uint64_t>(l.grid.x) * l.grid.y * l.grid.z, threads = static_cast<uint64_t>(l.block.x) * l.block.y * l.block.z;
    if (!blocks || !threads) return cudaErrorInvalidValue;
    if (threads > 1024) return cudaErrorInvalidValue;
    const nfc_module *mod = l.kernel->lib->mod;
    const size_t need = mod->work_size(&nl) + 64;
    const unsigned workers = static_cast<unsigned>(std::min<uint64_t>(pool->size(), blocks));
    const uint64_t step = std::max<uint64_t>(1, blocks / (workers * 8ull));
    std::atomic<uint64_t> next{0};
    std::atomic<int> bad{0};
    const auto t0 = std::chrono::steady_clock::now();
    if (trace > 1) std::fprintf(stderr, "nfcxx-cpu: %s %ux%ux%u blocks of %ux%ux%u ...\n", l.kernel->name.c_str(), l.grid.x, l.grid.y, l.grid.z, l.block.x, l.block.y, l.block.z);
    pool->run([&](unsigned i) {
      if (work[i].size() < need) work[i].resize(need);
      nfc_launch own = nl;
      own.worker = i;
      for (uint64_t b; (b = next.fetch_add(step)) < blocks;)
        if (mod->run_blocks(&own, b, std::min(blocks, b + step), work[i].data())) bad = 1;
    }, workers);
    if (trace) {   // NFCXX_CPU_TRACE=1: the time of each kernel at the end; 2: each launch as it is made, too
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      auto &e = times[l.kernel->name];
      e.first += ms;
      e.second++;
      if (nl.native) { auto &h = hand[l.kernel->name]; h.first += by_hand; h.second += blocks; }
      if (trace > 1) std::fprintf(stderr, "nfcxx-cpu: %s %.3f ms%s\n", l.kernel->name.c_str(), ms, bad ? " FAILED" : "");
    }
    return bad ? cudaErrorLaunchFailure : cudaSuccess;
  }
};
Ctx *ctx() {
  static Ctx *c = new Ctx;
  return c;
}

// ---- a Hexagon DSP as the device
struct Remote;
struct sigaction g_old_fault;
// The runtime's own allocations while it talks to the DSP are not mirrors (a program of lib/stdpar gives its `new` to
// nfcxx_cpu_mirror_alloc, the runtime's too): a request for one in the middle of another would mix the two.
thread_local int g_talking = 0;
std::atomic<size_t> g_mirrored{0};   // bytes of host memory that the DSP has a copy of
struct Talking {
  Talking() { g_talking++; }
  ~Talking() { g_talking--; }
};
extern Remote *g_remote;   // not null once an image for a DSP is there
void remote_bye();
struct Remote {
  std::vector<nfcxx_vk_library *> libs;
  bool up = false;
  std::string host, id;
  uint16_t port = 0;
  int fd = -1;
  std::map<uintptr_t, size_t> dev;                   // device memory: address -> size
  struct Pin { char *host; uint32_t dev; size_t n; std::vector<unsigned char> last; };
  std::map<uintptr_t, Pin> pins;                     // host memory with a copy on the DSP, by its host address
  // Host memory at the address of its copy on the DSP (nfcxx_cpu_mirror_alloc, lib/stdpar): a pointer into it is one on both
  // sides. Which side has the newer bytes is kept by the pages' protection: a launch sends what the host wrote and leaves the
  // host's pages without access, and the host's first read after it brings the DSP's bytes back, its first write marks it.
  // state: 0 the host's is newer (read and write), 3 the same but looked through (read), 1 both the same (read), 2 the DSP's is
  // newer (no access). Looked through: its words that are addresses are known, of other such memory (refs) and of host memory
  // that the DSP has no copy of (foreign, the first one), at every multiple of `step` bytes. Wide: a kernel that stores
  // addresses may have written it since, so it may lead to any other such memory.
  struct Mirror { uint32_t raw; size_t n; int state; uintptr_t foreign; std::vector<uintptr_t> refs; unsigned step; bool wide; };
  unsigned scan_step = 8;   // the smallest step that a launched kernel asked for
  std::map<uintptr_t, Mirror> mirrors;
  bool dead = false;                                 // no worker: said once
  size_t used = 0;
  struct Cmd { uint32_t op; std::string body; size_t answer; };
  struct Ans { uint32_t status; std::string body; };

  static void put(std::string &b, uint32_t v) { b.append(reinterpret_cast<const char *>(&v), 4); }
  static uint32_t get(const std::string &b, size_t at) { uint32_t v = 0; if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4); return v; }
  static cudaError_t status(uint32_t s) { return s == 0 ? cudaSuccess : s == 2 /* AEE_ENOMEMORY */ ? cudaErrorMemoryAllocation : cudaErrorLaunchFailure; }

  bool talk(onnx_remote::Request &rq, onnx_remote::Response &rs, bool quiet = false) {
    Talking t;
    for (int attempt = 0; attempt < 2; attempt++) {
      std::string err;
      if (fd < 0) fd = onnx_remote::connect_tcp(host, port);
      if (fd >= 0 && onnx_remote::send_request(fd, rq, err) && onnx_remote::receive_response(fd, rs, err)) {
        if (!rs.ok && !quiet) std::fprintf(stderr, "nfcxx: the Hexagon worker: %s\n", rs.error.c_str());
        return rs.ok;
      }
      if (fd >= 0) onnx_remote::close_socket(fd);
      fd = -1;
      if (attempt) std::fprintf(stderr, "nfcxx: the Hexagon worker at %s:%u: %s\n", host.c_str(), port, err.empty() ? "no connection" : err.c_str());
    }
    return false;
  }
  // The commands in as few runs as their sizes allow; one answer for each that ran. The first that fails ends it.
  cudaError_t exec(const std::vector<Cmd> &cmds, std::vector<Ans> &out) {
    Talking t;
    size_t at = 0;
    while (at < cmds.size()) {
      std::string in(8, 0);
      size_t answers = 8, n = 0;
      for (; at + n < cmds.size(); n++) {
        const Cmd &c = cmds[at + n];
        const size_t body = (c.body.size() + 7) / 8 * 8, ans = 8 + (c.answer + 7) / 8 * 8;
        if (in.size() + 8 + body > NFC_IO_BYTES || answers + ans > NFC_IO_BYTES) break;
        put(in, c.op);
        put(in, static_cast<uint32_t>(body));
        in += c.body;
        in.resize(in.size() + body - c.body.size(), 0);
        answers += ans;
      }
      if (n == 0) return cudaErrorInvalidValue;   // a command that is too long for a run: the callers cut their data
      const uint32_t magic = NFC_CMD_MAGIC, count = static_cast<uint32_t>(n);
      std::memcpy(&in[0], &magic, 4);
      std::memcpy(&in[4], &count, 4);
      in.resize(NFC_IO_BYTES, 0);
      onnx_remote::Request rq;
      rq.op = "run_compiled";
      rq.artifact_id = id;
      rq.inputs.resize(1);
      rq.inputs[0].shape = {static_cast<int64_t>(NFC_IO_BYTES)};
      rq.inputs[0].dtype = 2;
      rq.inputs[0].raw_data.assign(in.begin(), in.end());
      onnx_remote::Response rs;
      if (!talk(rq, rs) || rs.outputs.empty()) return cudaErrorUnknown;
      const std::string o(rs.outputs[0].raw_data.begin(), rs.outputs[0].raw_data.end());
      if (get(o, 0) != NFC_CMD_MAGIC) return cudaErrorUnknown;
      const uint32_t done = get(o, 4);
      size_t p = 8;
      for (uint32_t i = 0; i < done; i++) {
        const uint32_t st = get(o, p), len = get(o, p + 4);
        if (p + 8 + len > o.size()) return cudaErrorUnknown;
        out.push_back({st, o.substr(p + 8, len)});
        p += 8 + len;
        if (st) return status(st);
      }
      if (done != n) return cudaErrorUnknown;
      at += n;
    }
    return cudaSuccess;
  }
  cudaError_t one(uint32_t op, const std::string &body, size_t answer, std::string *ans = nullptr) {
    std::vector<Ans> out;
    const cudaError_t e = exec({Cmd{op, body, answer}}, out);
    if (e == cudaSuccess && ans) *ans = out.at(0).body;
    return e;
  }

  static std::string slurp(const std::string &path) {
    std::string d;
    if (FILE *f = std::fopen(path.c_str(), "rb")) {
      char b[65536];
      for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) d.append(b, n);
      std::fclose(f);
    }
    return d;
  }
  static std::string quoted(const std::string &s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
  }
  // A process that is killed does not unload its program, and the worker keeps it and its device memory. So each process writes
  // its program and its number to a file of the worker (in XDG_STATE_HOME or ~/.local/state, nfcxx/hexagon-HOST-PORT), and unloads
  // the programs that the file has of processes that are gone. add: this process starts; otherwise it ends.
  void remember(bool add) {
    const char *x = std::getenv("XDG_STATE_HOME"), *h = std::getenv("HOME");
    std::string dir = x && *x ? x : h && *h ? std::string(h) + "/.local/state" : "";
    if (dir.empty()) return;
    dir += "/nfcxx";
    std::string safe = host;
    for (char &c : safe) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-') c = '_';
    const std::string path = dir + "/hexagon-" + safe + "-" + std::to_string(port);
    mkdir(dir.substr(0, dir.rfind('/')).c_str(), 0700);
    mkdir(dir.c_str(), 0700);
    const int f = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (f < 0) return;
    if (flock(f, LOCK_EX) == 0) {
      std::string text, keep;
      char b[4096];
      for (ssize_t n; (n = ::read(f, b, sizeof b)) > 0;) text.append(b, static_cast<size_t>(n));
      std::set<std::string> live, gone;
      for (size_t p = 0; p < text.size();) {
        const size_t e = std::min(text.find('\n', p), text.size()), sp = text.find(' ', p);
        if (sp != std::string::npos && sp < e) {
          const std::string prog = text.substr(p, sp - p);
          const long pid = std::atol(text.c_str() + sp + 1);
          if (pid == static_cast<long>(getpid())) {
          } else if (pid > 0 && (kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM)) {
            live.insert(prog);
            keep += text.substr(p, e - p) + "\n";
          } else {
            gone.insert(prog);
          }
        }
        p = e + 1;
      }
      if (add) {
        for (const std::string &prog : gone) {
          if (prog == id || live.count(prog)) continue;
          onnx_remote::Request bye;
          bye.op = "unload";
          bye.artifact_id = prog;
          onnx_remote::Response r;
          talk(bye, r, true);
        }
        keep += id + " " + std::to_string(getpid()) + "\n";
      }
      if (ftruncate(f, 0) == 0 && lseek(f, 0, SEEK_SET) == 0 && ::write(f, keep.data(), keep.size()) < 0) {}
      flock(f, LOCK_UN);
    }
    close(f);
  }
  // The program: the modules linked with the DSP's side, loaded on the worker, and what it says of its kernels.
  cudaError_t connect() {
    if (up) return cudaSuccess;
    Talking t;
    const char *w = std::getenv("NFCXX_HEXAGON_WORKER");
    const std::string at = w ? w : "";
    const size_t colon = at.rfind(':');
    if (colon == std::string::npos) { std::fprintf(stderr, "nfcxx: NFCXX_HEXAGON_WORKER=HOST:PORT names the Hexagon worker that runs the kernels\n"); return cudaErrorNoDevice; }
    host = at.substr(0, colon);
    port = static_cast<uint16_t>(std::atoi(at.c_str() + colon + 1));
    // NFCXX_HEXAGON_PROGRAM=FILE: the linked program is kept in FILE and taken from it when it is there, so that a host without
    // the DSP's toolchain (the board itself) runs a program that was linked elsewhere. FILE is "NFCXXHP1", the DSP's
    // architecture, a line end, and the shared object. It has to be the one of this program's images: nothing checks that.
    const char *kept = std::getenv("NFCXX_HEXAGON_PROGRAM");
    std::string so, arch, dir;
    if (kept && *kept) {
      const std::string f = slurp(kept);
      const size_t nl = f.find('\n');
      if (f.rfind("NFCXXHP1", 0) == 0 && nl != std::string::npos) { arch = f.substr(8, nl - 8); so = f.substr(nl + 1); }
    }
    if (so.empty()) {
      std::string skel;
      if (const char *s = std::getenv("NFCXX_CUDA_HEXAGON_SKEL")) skel = s;
      else {
        Dl_info info;
        if (dladdr(reinterpret_cast<void *>(&cudaGetLastError), &info) && info.dli_fname) skel = std::string(info.dli_fname);
        skel = skel.substr(0, skel.rfind('/') == std::string::npos ? 0 : skel.rfind('/')) + "/cuda-hexagon";
      }
      std::vector<std::string> tc;
      {
        const std::string t = slurp(skel + "/toolchain.txt");
        for (size_t p = 0; p < t.size();) { const size_t e = t.find('\n', p); tc.push_back(t.substr(p, e - p)); p = e == std::string::npos ? t.size() : e + 1; }
      }
      if (tc.size() < 3) { std::fprintf(stderr, "nfcxx: %s is not there: run scripts/setup-cuda-hexagon.sh (or set NFCXX_CUDA_HEXAGON_SKEL)\n", (skel + "/toolchain.txt").c_str()); return cudaErrorNoDevice; }
      const char *tmp = std::getenv("TMPDIR");
      dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/nfcxx-hexagon-XXXXXX";
      if (!mkdtemp(&dir[0])) return cudaErrorUnknown;
      // -Bsymbolic: the program's own functions (libm's and libgcc's too) are the ones it calls. The DSP's loader would give it those
      // of a program that was loaded before it, and they are gone when that one is unloaded.
      std::string cmd = quoted(tc[0]) + " -Bdynamic -shared -Bsymbolic -export-dynamic -o " + quoted(dir + "/tg_graph.so") + " " + quoted(skel + "/skel_rpc.o") + " " + quoted(skel + "/skel.o") + " " +
                        quoted(skel + "/kernel_rt.o");
      for (size_t i = 0; i < libs.size(); i++) {
        const std::string o = dir + "/m" + std::to_string(i) + ".o";
        FILE *f = std::fopen(o.c_str(), "wb");
        if (!f || std::fwrite(libs[i]->object.data(), 1, libs[i]->object.size(), f) != libs[i]->object.size()) return cudaErrorUnknown;
        std::fclose(f);
        libs[i]->module = static_cast<uint32_t>(i);
        cmd += " " + quoted(o);
      }
      for (const std::string &f : native_files()) cmd += " " + quoted(f);
      cmd += " " + quoted(tc[1] + "/libm.a") + " " + quoted(tc[1] + "/libgcc.a") + " " + quoted(tc[1] + "/libgcc.so") + " 1>&2";
      if (std::system(cmd.c_str()) != 0) { std::fprintf(stderr, "nfcxx: the program for the DSP does not link (%s)\n", dir.c_str()); return cudaErrorInvalidKernelImage; }
      so = slurp(dir + "/tg_graph.so");
      arch = tc[2];
      for (const char *f : {"/tg_graph.so"}) std::remove((dir + f).c_str());
      for (size_t i = 0; i < libs.size(); i++) std::remove((dir + "/m" + std::to_string(i) + ".o").c_str());
      rmdir(dir.c_str());
      if (kept && *kept) {
        if (FILE *f = std::fopen(kept, "wb")) {
          const std::string head = "NFCXXHP1" + arch + "\n";
          std::fwrite(head.data(), 1, head.size(), f);
          std::fwrite(so.data(), 1, so.size(), f);
          std::fclose(f);
        }
      }
    } else {
      for (size_t i = 0; i < libs.size(); i++) libs[i]->module = static_cast<uint32_t>(i);
    }
    const std::string io = std::to_string(NFC_IO_BYTES);
    const char *th = std::getenv("NFCXX_HEXAGON_THREADS");   // the DSP's threads for a launch's blocks, 1 to 4
    const std::string threads = std::to_string(std::max(1, std::min(4, th && *th ? std::atoi(th) : 4)));
    const std::string program = "ncalls 1\nthreads " + threads + "\noutput_bytes " + io + "\noutput_align 128\ninput 0 2 " + io + " 0\noutput 2 " + io + " " + io + "\n";
    for (char &c : arch) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    std::string art = "TGHX" + arch + std::string(1, '\0');
    auto file = [&](const std::string &name, const std::string &data) {
      put(art, static_cast<uint32_t>(name.size()));
      art += name;
      const uint64_t n = data.size();
      art.append(reinterpret_cast<const char *>(&n), 8);
      art += data;
    };
    put(art, 3);
    file("tg_graph.so", so);
    file("blob.bin", std::string(1, '\0'));
    file("program.txt", program);
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : art) h = (h ^ c) * 1099511628211ull;
    char name[32];
    std::snprintf(name, sizeof name, "cuda%016llx", static_cast<unsigned long long>(h));
    id = name;
    remember(true);   // (before the program is loaded: what it unloads gives the DSP its memory back)
    onnx_remote::Request rq;
    rq.op = "load_compiled";
    rq.artifact_id = id;
    rq.artifact.assign(art.begin(), art.end());
    onnx_remote::Response rs;
    if (!talk(rq, rs)) return cudaErrorNoDevice;
    up = true;
    std::atexit(remote_bye);   // the worker keeps a program until it is told otherwise
    one(NFC_OP_RESET, "", 0);  // the memory of a client of this program that was killed (a program from before the command refuses it)

    std::string a;
    std::string all(4, '\xff');
    if (one(NFC_OP_INFO, all, 8, &a) != cudaSuccess || get(a, 0) != libs.size() || get(a, 4) != NFC_IO_BYTES) { up = false; return cudaErrorInvalidKernelImage; }
    for (size_t m = 0; m < libs.size(); m++) {
      std::string q;
      put(q, static_cast<uint32_t>(m));
      if (one(NFC_OP_INFO, q, NFC_IO_BYTES - 64, &a) != cudaSuccess) { up = false; return cudaErrorInvalidKernelImage; }
      size_t p = 0;
      auto word = [&] { const uint32_t v = get(a, p); p += 4; return v; };
      auto text = [&] { const uint32_t n = word(); std::string s = a.substr(std::min(p, a.size()), n); p += (n + 3) / 4 * 4; return s; };
      const uint32_t nk = word();
      for (uint32_t i = 0; i < nk; i++) {
        const std::string n = text();
        auto &k = libs[m]->kernels[n];
        if (!k) { k = std::make_unique<nfcxx_vk_kernel>(); k->name = n; k->lib = libs[m]; }
        k->args_size = word();
        k->shared_size = word();
        word();
        const uint32_t np = word();
        k->params.clear();
        for (uint32_t j = 0; j < 2 * np; j++) k->params.push_back(word());
        k->index = i;
        k->known = true;
        if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: module %zu kernel %u %s\n", m, i, n.c_str());
      }
      const uint32_t nv = word();
      for (uint32_t i = 0; i < nv; i++) { const std::string n = text(); const uint32_t addr = word(), size = word(); libs[m]->vars[n] = {addr, size}; }
    }
    return cudaSuccess;
  }

  bool is_dev(const void *p) const {
    auto it = dev.upper_bound(reinterpret_cast<uintptr_t>(p));
    if (it == dev.begin()) return false;
    --it;
    return reinterpret_cast<uintptr_t>(p) < it->first + std::max<size_t>(1, it->second);
  }
  Pin *pin_of(const void *p) {
    auto it = pins.upper_bound(reinterpret_cast<uintptr_t>(p));
    if (it == pins.begin()) return nullptr;
    --it;
    return reinterpret_cast<uintptr_t>(p) < it->first + std::max<size_t>(1, it->second.n) ? &it->second : nullptr;
  }
  cudaError_t alloc(void **p, size_t size, bool pinned) {
    if (cudaError_t e = connect()) return e;
    if (size > 0x7fffffffu) return cudaErrorMemoryAllocation;
    std::string q, a;
    put(q, static_cast<uint32_t>(std::max<size_t>(size, 8)));
    if (cudaError_t e = one(NFC_OP_ALLOC, q, 4, &a)) return e;
    const uint32_t addr = get(a, 0);
    used += size;
    if (!pinned) { dev[addr] = size; *p = reinterpret_cast<void *>(static_cast<uintptr_t>(addr)); return cudaSuccess; }
    void *m = nullptr;
    if (posix_memalign(&m, 4096, std::max<size_t>(size, 1))) return cudaErrorMemoryAllocation;
    std::memset(m, 0, size);
    pins[reinterpret_cast<uintptr_t>(m)] = Pin{static_cast<char *>(m), addr, size, std::vector<unsigned char>(size, 0)};
    fill(reinterpret_cast<void *>(static_cast<uintptr_t>(addr)), 0, size);
    *p = m;
    return cudaSuccess;
  }
  cudaError_t release(void *p) {
    if (!p) return cudaSuccess;
    uint32_t addr;
    if (auto it = pins.find(reinterpret_cast<uintptr_t>(p)); it != pins.end()) {
      addr = it->second.dev;
      used -= it->second.n;
      std::free(it->second.host);
      pins.erase(it);
    } else if (auto d = dev.find(reinterpret_cast<uintptr_t>(p)); d != dev.end()) {
      addr = static_cast<uint32_t>(d->first);
      used -= d->second;
      dev.erase(d);
    } else {
      return cudaErrorInvalidValue;
    }
    std::string q;
    put(q, addr);
    return one(NFC_OP_FREE, q, 0);
  }
  cudaError_t write(uint32_t addr, const char *src, size_t n) {
    std::vector<Cmd> cmds;
    const size_t step = NFC_IO_BYTES - 64;
    for (size_t o = 0; o < n; o += step) {
      const size_t k = std::min(step, n - o);
      std::string q;
      put(q, addr + static_cast<uint32_t>(o));
      put(q, static_cast<uint32_t>(k));
      q.append(src + o, k);
      cmds.push_back({NFC_OP_WRITE, q, 0});
    }
    std::vector<Ans> out;
    return exec(cmds, out);
  }
  cudaError_t read(char *dst, uint32_t addr, size_t n) {
    std::vector<Cmd> cmds;
    const size_t step = NFC_IO_BYTES - 64;
    for (size_t o = 0; o < n; o += step) {
      std::string q;
      put(q, addr + static_cast<uint32_t>(o));
      put(q, static_cast<uint32_t>(std::min(step, n - o)));
      cmds.push_back({NFC_OP_READ, q, std::min(step, n - o)});
    }
    std::vector<Ans> out;
    if (cudaError_t e = exec(cmds, out)) return e;
    for (size_t i = 0, o = 0; i < out.size(); i++, o += step) std::memcpy(dst + o, out[i].body.data(), std::min(step, n - o));
    return cudaSuccess;
  }
  cudaError_t fill(void *p, int v, size_t n) {
    std::string q;
    put(q, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)));
    put(q, static_cast<uint32_t>(v));
    put(q, static_cast<uint32_t>(n));
    return one(NFC_OP_FILL, q, 0);
  }
  cudaError_t copy(void *dst, const void *src, size_t n, cudaMemcpyKind kind) {
    bool d = kind == cudaMemcpyHostToDevice || kind == cudaMemcpyDeviceToDevice, s = kind == cudaMemcpyDeviceToHost || kind == cudaMemcpyDeviceToDevice;
    if (kind == cudaMemcpyDefault) { d = is_dev(dst); s = is_dev(src); }
    if (!n) return cudaSuccess;
    if (d || s) if (cudaError_t e = connect()) return e;
    if (d && s) {
      std::string q;
      put(q, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(dst)));
      put(q, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(src)));
      put(q, static_cast<uint32_t>(n));
      return one(NFC_OP_COPY, q, 0);
    }
    if (d) return write(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(dst)), static_cast<const char *>(src), n);
    if (s) return read(static_cast<char *>(dst), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(src)), n);
    std::memmove(dst, src, n);
    return cudaSuccess;
  }
  // Launches in their order, as one list of commands: the host memory that changed goes first, and all of it is read back last.
  cudaError_t launch(const std::vector<const Launch *> &ls, std::map<std::string, std::pair<double, uint64_t>> *times,
                     std::map<std::string, std::pair<uint64_t, uint64_t>> *hand) {
    if (cudaError_t e = connect()) return e;
    std::vector<Cmd> cmds;
    const size_t small = 4096;   // host memory above this is not watched: a copy brings it over
    for (auto &pp : pins) {
      Pin &p = pp.second;
      if (p.n > small || std::memcmp(p.host, p.last.data(), p.n) == 0) continue;
      std::string q;
      put(q, p.dev);
      put(q, static_cast<uint32_t>(p.n));
      q.append(p.host, p.n);
      cmds.push_back({NFC_OP_WRITE, q, 0});
    }
    const size_t first = cmds.size();
    for (const Launch *l : ls) {
      if (!l->kernel->known) return cudaErrorInvalidDeviceFunction;
      std::string q;
      put(q, l->kernel->lib->module);
      put(q, l->kernel->index);
      for (unsigned v : {l->grid.x, l->grid.y, l->grid.z, l->block.x, l->block.y, l->block.z}) put(q, v);
      put(q, l->smem);
      put(q, static_cast<uint32_t>(l->args.size()));
      q.append(reinterpret_cast<const char *>(l->args.data()), l->args.size());
      cmds.push_back({NFC_OP_LAUNCH, q, 32});
    }
    const size_t reads = cmds.size();
    std::vector<Pin *> watched;
    for (auto &pp : pins) {
      Pin &p = pp.second;
      if (p.n > small) continue;
      std::string q;
      put(q, p.dev);
      put(q, static_cast<uint32_t>(p.n));
      cmds.push_back({NFC_OP_READ, q, p.n});
      watched.push_back(&p);
    }
    std::vector<Ans> out;
    const cudaError_t e = exec(cmds, out);
    for (size_t i = first; i < reads && i < out.size(); i++) {
      uint64_t us = 0;
      if (out[i].body.size() >= 8) std::memcpy(&us, out[i].body.data(), 8);
      if (times) { auto &t = (*times)[ls[i - first]->kernel->name]; t.first += static_cast<double>(us) / 1e3; t.second++; }
      if (hand && out[i].body.size() >= 16 && get(out[i].body, 12)) {
        const Launch &l = *ls[i - first];
        auto &h = (*hand)[l.kernel->name];
        h.first += get(out[i].body, 8);
        h.second += static_cast<uint64_t>(l.grid.x) * l.grid.y * l.grid.z;
      }
      if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: %s %.3f ms on the DSP%s\n", ls[i - first]->kernel->name.c_str(), static_cast<double>(us) / 1e3, out[i].status ? " FAILED" : "");
      // what its threads printed: the DSP keeps the last NFC_PRINT_BYTES in a ring
      if (out[i].body.size() >= 28 && get(out[i].body, 20) != get(out[i].body, 16)) {
        const uint32_t end = get(out[i].body, 20), ring = get(out[i].body, 24);
        const uint32_t n = std::min<uint32_t>(end - get(out[i].body, 16), NFC_PRINT_BYTES), at = (end - n) % NFC_PRINT_BYTES;
        const uint32_t head = std::min(n, NFC_PRINT_BYTES - at);
        std::string text(n, 0);
        if (read(&text[0], ring + at, head) == cudaSuccess && (n == head || read(&text[head], ring, n - head) == cudaSuccess)) {
          std::fwrite(text.data(), 1, n, stdout);
          std::fflush(stdout);
        }
      }
    }
    for (size_t i = reads; i < out.size(); i++) {
      Pin &p = *watched[i - reads];
      if (out[i].status || out[i].body.size() < p.n) continue;
      std::memcpy(p.host, out[i].body.data(), p.n);
      std::memcpy(p.last.data(), out[i].body.data(), p.n);
    }
    return e;
  }

  Mirror *mirror_of(uintptr_t a, uintptr_t *base) {
    auto it = mirrors.upper_bound(a);
    if (it == mirrors.begin()) return nullptr;
    --it;
    if (a > it->first + it->second.n) return nullptr;   // the end is in: a range's last iterator
    if (base) *base = it->first;
    return &it->second;
  }
  static void on_fault(int sig, siginfo_t *info, void *uc);
  void *mirror_alloc(size_t bytes) {
    if (dead || bytes == 0 || bytes > 0x7ffff000u) return nullptr;
    if (connect() != cudaSuccess) { dead = true; return nullptr; }
    static bool handler = false;
    if (!handler) {
      struct sigaction sa{};
      sa.sa_sigaction = &Remote::on_fault;
      sa.sa_flags = SA_SIGINFO | SA_NODEFER;
      sigemptyset(&sa.sa_mask);
      if (sigaction(SIGSEGV, &sa, &g_old_fault) != 0) return nullptr;
      handler = true;
    }
    const size_t n = (bytes + 4095) & ~static_cast<size_t>(4095);
    // The DSP's address may be one that the host uses already (its program, its heap): the DSP then gives another, while the
    // ones that did not serve are held.
    std::vector<uint32_t> held;
    uint32_t raw = 0;
    uintptr_t at = 0;
    void *m = MAP_FAILED;
    for (int attempt = 0; attempt < 8 && m == MAP_FAILED; attempt++) {
      std::string q, a;
      put(q, static_cast<uint32_t>(n + 4096));   // a page more: the copy starts at a page, as the host's mapping must
      if (one(NFC_OP_ALLOC, q, 4, &a) != cudaSuccess) break;
      raw = get(a, 0);
      at = (static_cast<uintptr_t>(raw) + 4095) & ~static_cast<uintptr_t>(4095);
      m = mmap(reinterpret_cast<void *>(at), n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
      if (m != MAP_FAILED && m != reinterpret_cast<void *>(at)) { munmap(m, n); m = MAP_FAILED; }   // a kernel without MAP_FIXED_NOREPLACE
      if (m == MAP_FAILED) held.push_back(raw);
    }
    for (uint32_t h : held) {
      std::string f;
      put(f, h);
      one(NFC_OP_FREE, f, 0);
    }
    if (m == MAP_FAILED) return nullptr;
    mirrors[at] = Mirror{raw, n, 0, 0, {}, 8, false};
    used += n;
    g_mirrored += n;
    return m;
  }
  bool mirror_free(void *p) {
    auto it = mirrors.find(reinterpret_cast<uintptr_t>(p));
    if (it == mirrors.end()) return false;
    munmap(p, it->second.n);
    used -= it->second.n;
    g_mirrored -= it->second.n;
    std::string q;
    put(q, it->second.raw);
    mirrors.erase(it);
    if (up && !g_ended) one(NFC_OP_FREE, q, 0);
    return true;
  }
  // A fault at `a`: true when it was the first read or write of a mirror since a launch or a send, which is now allowed.
  bool mirror_fault(uintptr_t a) {
    uintptr_t base = 0;
    Mirror *m = mirror_of(a, &base);
    if (!m || a >= base + m->n || m->state == 0) return false;   // (a write to memory in state 1 or 3 makes it 0 again)
    char *host = reinterpret_cast<char *>(base);
    mprotect(host, m->n, PROT_READ | PROT_WRITE);
    if (m->state == 2) {
      if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: %zu bytes of host memory at %p from the DSP\n", m->n, static_cast<void *>(host));
      if (read(host, static_cast<uint32_t>(base), m->n) != cudaSuccess) {
        std::fprintf(stderr, "nfcxx: the DSP's copy of host memory at %p cannot be read\n", static_cast<void *>(host));
        std::abort();
      }
      mprotect(host, m->n, PROT_READ);
      m->state = 1;
    } else {
      m->state = 0;
    }
    return true;
  }
  // Before a system call reads (or with `write` fills) n bytes at a: the kernel does not come to the handler of faults as the
  // program's own reads and writes do, so what they would have done to such memory in that range is done here.
  void touch(uintptr_t a, size_t n, bool write) {
    if (n == 0 || mirrors.empty()) return;
    auto it = mirrors.upper_bound(a);
    if (it != mirrors.begin()) --it;
    for (; it != mirrors.end() && it->first < a + n; ++it) {
      if (it->first + it->second.n <= a) continue;
      if (it->second.state == 2) mirror_fault(it->first);            // the DSP's bytes
      if (write && it->second.state != 0) mirror_fault(it->first);   // the host's are the newer ones from here on
    }
  }
  // The ranges of this process's memory (/proc/self/maps), in order: for the words of copied memory that may be addresses.
  static std::vector<std::pair<uintptr_t, uintptr_t>> host_ranges() {
    std::vector<std::pair<uintptr_t, uintptr_t>> r;
    if (FILE *f = std::fopen("/proc/self/maps", "r")) {
      char line[512];
      while (std::fgets(line, sizeof line, f)) {
        unsigned long long lo = 0, hi = 0;
        if (std::sscanf(line, "%llx-%llx", &lo, &hi) == 2 && hi > lo) r.push_back({static_cast<uintptr_t>(lo), static_cast<uintptr_t>(hi)});
      }
      std::fclose(f);
    }
    std::sort(r.begin(), r.end());
    return r;
  }
  // The words of host memory that is about to be sent: which are addresses of other copied memory, and whether one is an address
  // of host memory without a copy. The DSP's kernels would follow such a word to an address of their own.
  void look_through(uintptr_t base, Mirror &m, std::vector<std::pair<uintptr_t, uintptr_t>> &ranges) {
    m.foreign = 0;
    m.refs.clear();
    m.step = scan_step;
    m.wide = false;
    const uintptr_t lowest = mirrors.begin()->first, highest = mirrors.rbegin()->first + mirrors.rbegin()->second.n;
    uintptr_t last_ref = 0;
    const char *w = reinterpret_cast<const char *>(base);
    for (size_t i = 0, n = m.n - 8, step = scan_step; i <= n; i += step) {
      uint64_t v;
      std::memcpy(&v, w + i, 8);
      if (v < (1ull << 32)) {
        if (v < lowest || v > highest) continue;
        uintptr_t at = 0;
        if (mirror_of(static_cast<uintptr_t>(v), &at) && at != base && at != last_ref) {
          last_ref = at;
          if (std::find(m.refs.begin(), m.refs.end(), at) == m.refs.end()) m.refs.push_back(at);
        }
      } else if ((v >> 48) == 0) {
        if (ranges.empty()) ranges = host_ranges();
        auto it = std::upper_bound(ranges.begin(), ranges.end(), std::make_pair(static_cast<uintptr_t>(v), ~static_cast<uintptr_t>(0)));
        if (it != ranges.begin() && v < (--it)->second) { m.foreign = static_cast<uintptr_t>(v); return; }
      }
    }
  }
  // A launch whose argument (a loop body) is `size` bytes at f, with what may be a pointer at the offsets `words`: 1 when one
  // of them is to host memory that the DSP has no copy of, or leads to such memory through the words of copied memory.
  // `flags` are what the build read from the kernel's code: in the low byte the step of the addresses that it reads from
  // copied memory (8, or less for packed structs; 0: it makes addresses from numbers, so nothing is known and the loop is
  // the host's), and 0x100 when it stores addresses.
  int mirror_launch(Launch &l, const void *f, size_t size, const unsigned *words, size_t count, unsigned flags) {
    const unsigned step = flags & 0xff;
    if (step == 0) {
      if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: %s: it makes an address from a number, which may be one of host memory that the DSP has no copy of\n", l.kernel->name.c_str());
      return 1;
    }
    if (step < scan_step) scan_step = step;
    std::vector<uintptr_t> reach;
    for (size_t i = 0; i < count; i++) {
      const size_t o = words[i];
      if (o + 8 > size) continue;
      uint64_t v;
      std::memcpy(&v, static_cast<const char *>(f) + o, 8);
      uintptr_t at = 0;
      if (v >= (1ull << 32)) {
        unsigned char in = 0;
        if (mincore(reinterpret_cast<void *>(v & ~4095ull), 1, &in) == 0) {   // an address of this process (the call fails for what is none)
          if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: %s: its argument has %p at offset %zu, host memory that the DSP has no copy of\n", l.kernel->name.c_str(), reinterpret_cast<void *>(v), o);
          return 1;
        }
      } else if (mirror_of(static_cast<uintptr_t>(v), &at) && std::find(reach.begin(), reach.end(), at) == reach.end()) {
        reach.push_back(at);
      }
    }
    std::vector<std::pair<uintptr_t, uintptr_t>> ranges;
    for (auto &mm : mirrors) {
      Mirror &m = mm.second;
      if (m.state != 0) {
        // looked through with a larger step, or written by a kernel since: again, where the host has the bytes. Without them
        // (the DSP's copy is newer) a larger step needs them back; what a kernel wrote is covered below.
        if (m.step > scan_step && m.state == 2) mirror_fault(mm.first);
        if (m.state != 2 && (m.wide || m.step > scan_step)) look_through(mm.first, m, ranges);
        continue;
      }
      look_through(mm.first, m, ranges);
      mprotect(reinterpret_cast<void *>(mm.first), m.n, PROT_READ);   // (a write from here on makes it 0 again)
      m.state = 3;
    }
    for (size_t i = 0; i < reach.size(); i++) {   // what the body's pointers lead to
      const Mirror &m = mirrors.at(reach[i]);
      if (m.wide)   // a kernel may have stored the address of any other one in it
        for (auto &mm : mirrors)
          if (std::find(reach.begin(), reach.end(), mm.first) == reach.end()) reach.push_back(mm.first);
      if (m.foreign) {
        if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: %s: host memory at %p, which the DSP has a copy of, has the address %p of host memory that it has no copy of\n", l.kernel->name.c_str(), reinterpret_cast<void *>(reach[i]), reinterpret_cast<void *>(m.foreign));
        return 1;
      }
      for (uintptr_t r : m.refs)
        if (mirrors.count(r) && std::find(reach.begin(), reach.end(), r) == reach.end()) reach.push_back(r);
    }
    for (auto &mm : mirrors) {
      Mirror &m = mm.second;
      if (m.state != 3) continue;
      if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: %zu bytes of host memory at %p to the DSP\n", m.n, reinterpret_cast<void *>(mm.first));
      if (cudaError_t e = write(static_cast<uint32_t>(mm.first), reinterpret_cast<const char *>(mm.first), m.n)) return e;
      m.state = 1;
    }
    const cudaError_t e = launch({&l}, ctx()->trace ? &ctx()->times : nullptr, nullptr);
    for (auto &mm : mirrors) {
      mprotect(reinterpret_cast<void *>(mm.first), mm.second.n, PROT_NONE);
      mm.second.state = 2;
    }
    if (flags & 0x100)
      for (uintptr_t r : reach) mirrors.at(r).wide = true;
    return e;
  }
};
Remote *g_remote = nullptr;
void Remote::on_fault(int sig, siginfo_t *info, void *uc) {
  {
    Lock g(g_lock);
    Talking t;
    if (g_remote && g_remote->mirror_fault(reinterpret_cast<uintptr_t>(info->si_addr))) return;
  }
  if (g_old_fault.sa_flags & SA_SIGINFO) {
    if (g_old_fault.sa_sigaction) return g_old_fault.sa_sigaction(sig, info, uc);
  } else if (g_old_fault.sa_handler != SIG_DFL && g_old_fault.sa_handler != SIG_IGN) {
    return g_old_fault.sa_handler(sig);
  }
  signal(SIGSEGV, SIG_DFL);   // the fault is the program's: it happens again when this returns
}
void remote_bye() {
  if (!g_remote || !g_remote->up) return;
  onnx_remote::Request bye;
  bye.op = "unload";
  bye.artifact_id = g_remote->id;
  onnx_remote::Response r;
  g_remote->talk(bye, r);
  g_remote->remember(false);
  g_ended = true;
}

std::map<const void *, nfcxx_vk_kernel *> &named() {
  static std::map<const void *, nfcxx_vk_kernel *> m;
  return m;
}
nfcxx_vk_kernel *kernel_of(const void *func) {
  auto it = named().find(func);
  return it == named().end() ? nullptr : it->second;
}
void pack(Launch &l, void **args) {
  const nfcxx_vk_kernel *k = l.kernel;
  l.args.assign(std::max<size_t>(8, (k->args_size + 7) / 8 * 8), 0);
  for (size_t i = 0; i < k->params.size() / 2; i++) std::memcpy(l.args.data() + k->params[2 * i], args[i], k->params[2 * i + 1]);
}
cudaError_t allocate(void **p, size_t size, bool host) {
  Lock g(g_lock);
  if (g_ended) return fail(cudaErrorInitializationError);
  if (g_remote) return fail(g_remote->alloc(p, size, host));
  void *m = nullptr;
  if (posix_memalign(&m, 4096, std::max<size_t>(size, 1))) return fail(cudaErrorMemoryAllocation);
  ctx()->buffers[reinterpret_cast<uintptr_t>(m)] = {size, host};
  ctx()->used += size;
  *p = m;
  return cudaSuccess;
}
cudaError_t release(void *p) {
  Lock g(g_lock);
  if (g_ended) return fail(cudaErrorInitializationError);
  if (g_remote) return fail(g_remote->release(p));
  if (!p) return cudaSuccess;
  auto it = ctx()->buffers.find(reinterpret_cast<uintptr_t>(p));
  if (it == ctx()->buffers.end()) return fail(cudaErrorInvalidValue);
  ctx()->used -= it->second.first;
  ctx()->buffers.erase(it);
  std::free(p);
  return cudaSuccess;
}
#if defined(__x86_64__)
const char *kArch = "x86_64";
#elif defined(__aarch64__)
const char *kArch = "aarch64";
#else
const char *kArch = "unknown";
#endif

}  // namespace

extern "C" {

const char *cudaGetErrorName(cudaError_t e) {
  switch (e) {
    case cudaSuccess: return "cudaSuccess";
    case cudaErrorInvalidValue: return "cudaErrorInvalidValue";
    case cudaErrorMemoryAllocation: return "cudaErrorMemoryAllocation";
    case cudaErrorNoDevice: return "cudaErrorNoDevice";
    case cudaErrorInvalidDevice: return "cudaErrorInvalidDevice";
    case cudaErrorInvalidKernelImage: return "cudaErrorInvalidKernelImage";
    case cudaErrorInvalidDeviceFunction: return "cudaErrorInvalidDeviceFunction";
    case cudaErrorInvalidSymbol: return "cudaErrorInvalidSymbol";
    case cudaErrorNotReady: return "cudaErrorNotReady";
    case cudaErrorLaunchFailure: return "cudaErrorLaunchFailure";
    case cudaErrorNotSupported: return "cudaErrorNotSupported";
    default: return "cudaErrorUnknown";
  }
}
const char *cudaGetErrorString(cudaError_t e) {
  switch (e) {
    case cudaSuccess: return "no error";
    case cudaErrorInvalidValue: return "invalid argument";
    case cudaErrorMemoryAllocation: return "out of memory";
    case cudaErrorNoDevice: return "no device";
    case cudaErrorInvalidDevice: return "invalid device ordinal";
    case cudaErrorInvalidKernelImage: return "device kernel image is invalid (it is not for this processor, or it does not load)";
    case cudaErrorInvalidDeviceFunction: return "invalid device function";
    case cudaErrorInvalidSymbol: return "named symbol not found";
    case cudaErrorNotReady: return "device not ready";
    case cudaErrorLaunchFailure: return "a thread of the kernel trapped, or the threads of a block waited for each other without end";
    case cudaErrorNotSupported: return "operation not supported on a processor";
    default: return "unknown error";
  }
}
cudaError_t cudaGetLastError(void) { Lock g(g_lock); const cudaError_t e = g_last; g_last = cudaSuccess; return e; }
cudaError_t cudaPeekAtLastError(void) { Lock g(g_lock); return g_last; }

cudaError_t cudaGetDeviceCount(int *n) { *n = 1; return cudaSuccess; }
cudaError_t cudaGetDevice(int *d) { *d = 0; return cudaSuccess; }
cudaError_t cudaSetDevice(int d) { return d == 0 ? cudaSuccess : fail(cudaErrorInvalidDevice); }
cudaError_t cudaDeviceSynchronize(void) { return cudaSuccess; }
cudaError_t cudaDeviceGetAttribute(int *v, cudaDeviceAttr a, int) {
  Lock g(g_lock);
  if (a == cudaDevAttrMaxThreadsPerBlock) *v = 1024;
  else if (a == cudaDevAttrMultiProcessorCount) *v = g_remote ? 4 : static_cast<int>(ctx()->pool->size());
  else return fail(cudaErrorInvalidValue);
  return cudaSuccess;
}
cudaError_t cudaDeviceGetStreamPriorityRange(int *least, int *greatest) { *least = *greatest = 0; return cudaSuccess; }
cudaError_t cudaMemGetInfo(size_t *free_bytes, size_t *total) {
  Lock g(g_lock);
  if (g_remote) {   // the DSP's heap: NFCXX_HEXAGON_MEMORY megabytes (default 1536)
    const char *m = std::getenv("NFCXX_HEXAGON_MEMORY");
    const size_t all = static_cast<size_t>(m && *m ? std::atoi(m) : 1536) << 20;
    if (total) *total = all;
    if (free_bytes) *free_bytes = all > g_remote->used ? all - g_remote->used : 0;
    return cudaSuccess;
  }
  const size_t all = static_cast<size_t>(sysconf(_SC_PHYS_PAGES)) * static_cast<size_t>(sysconf(_SC_PAGE_SIZE));
  if (total) *total = all;
  if (free_bytes) *free_bytes = all > ctx()->used ? all - ctx()->used : 0;
  return cudaSuccess;
}

cudaError_t cudaMalloc(void **p, size_t size) { return allocate(p, size, false); }
cudaError_t cudaHostAlloc(void **p, size_t size, unsigned int) { return allocate(p, size, true); }
cudaError_t cudaHostGetDevicePointer(void **device, void *host, unsigned int) {
  Lock g(g_lock);
  *device = host;
  if (!g_remote) return cudaSuccess;
  Remote::Pin *p = g_remote->pin_of(host);
  if (!p) return fail(cudaErrorInvalidValue);
  *device = reinterpret_cast<void *>(static_cast<uintptr_t>(p->dev) + static_cast<uintptr_t>(static_cast<char *>(host) - p->host));
  return cudaSuccess;
}
cudaError_t cudaPointerGetAttributes(cudaPointerAttributes *a, const void *p) {
  Lock g(g_lock);
  *a = {};
  if (g_remote) {
    if (g_remote->is_dev(p)) { a->type = cudaMemoryTypeDevice; a->devicePointer = const_cast<void *>(p); return cudaSuccess; }
    for (auto &pp : g_remote->pins) {   // the DSP's copy of host memory
      const uintptr_t at = reinterpret_cast<uintptr_t>(p), d = pp.second.dev;
      if (at < d || at >= d + std::max<size_t>(1, pp.second.n)) continue;
      a->type = cudaMemoryTypeHost;
      a->devicePointer = const_cast<void *>(p);
      a->hostPointer = pp.second.host + (at - d);
      return cudaSuccess;
    }
    if (Remote::Pin *h = g_remote->pin_of(p)) {
      a->type = cudaMemoryTypeHost;
      a->hostPointer = const_cast<void *>(p);
      a->devicePointer = reinterpret_cast<void *>(static_cast<uintptr_t>(h->dev) + static_cast<uintptr_t>(static_cast<const char *>(p) - h->host));
    }
    return cudaSuccess;
  }
  auto &b = ctx()->buffers;
  auto it = b.upper_bound(reinterpret_cast<uintptr_t>(p));
  if (it == b.begin()) return cudaSuccess;
  --it;
  if (reinterpret_cast<uintptr_t>(p) >= it->first + std::max<size_t>(1, it->second.first)) return cudaSuccess;
  a->type = it->second.second ? cudaMemoryTypeHost : cudaMemoryTypeDevice;
  a->devicePointer = const_cast<void *>(p);
  a->hostPointer = it->second.second ? const_cast<void *>(p) : nullptr;
  return cudaSuccess;
}
cudaError_t cudaFree(void *p) { return release(p); }
cudaError_t cudaFreeHost(void *p) { return release(p); }
cudaError_t cudaMemcpy(void *dst, const void *src, size_t n, cudaMemcpyKind kind) {
  if (g_remote) { Lock g(g_lock); return fail(g_remote->copy(dst, src, n, kind)); }
  std::memmove(dst, src, n);
  return cudaSuccess;
}
cudaError_t cudaMemcpyAsync(void *dst, const void *src, size_t n, cudaMemcpyKind k, cudaStream_t) { return cudaMemcpy(dst, src, n, k); }
cudaError_t cudaMemset(void *p, int v, size_t n) {
  if (g_remote) { Lock g(g_lock); return fail(g_remote->fill(p, v, n)); }
  std::memset(p, v, n);
  return cudaSuccess;
}
cudaError_t cudaMemsetAsync(void *p, int v, size_t n, cudaStream_t) { return cudaMemset(p, v, n); }

cudaError_t cudaStreamCreateWithFlags(cudaStream_t *s, unsigned int) { *s = new nfcxx_vk_stream{0}; return cudaSuccess; }
cudaError_t cudaStreamCreate(cudaStream_t *s) { return cudaStreamCreateWithFlags(s, 0); }
cudaError_t cudaStreamDestroy(cudaStream_t s) { delete s; return cudaSuccess; }
cudaError_t cudaStreamSynchronize(cudaStream_t) { return cudaSuccess; }
cudaError_t cudaStreamQuery(cudaStream_t) { return cudaSuccess; }
cudaError_t cudaStreamWaitEvent(cudaStream_t, cudaEvent_t, unsigned int) { return cudaSuccess; }

cudaError_t cudaEventCreateWithFlags(cudaEvent_t *e, unsigned int) { *e = new nfcxx_vk_event{0}; return cudaSuccess; }
cudaError_t cudaEventCreate(cudaEvent_t *e) { return cudaEventCreateWithFlags(e, 0); }
cudaError_t cudaEventRecord(cudaEvent_t, cudaStream_t) { return cudaSuccess; }
cudaError_t cudaEventQuery(cudaEvent_t) { return cudaSuccess; }
cudaError_t cudaEventSynchronize(cudaEvent_t) { return cudaSuccess; }
cudaError_t cudaEventElapsedTime(float *, cudaEvent_t, cudaEvent_t) { return fail(cudaErrorNotSupported); }
cudaError_t cudaEventDestroy(cudaEvent_t e) { delete e; return cudaSuccess; }

cudaError_t cudaLibraryLoadData(cudaLibrary_t *out, const void *image, void *, void *, unsigned, void *, void *, unsigned) {
  Lock g(g_lock);
  const char *p = static_cast<const char *>(image);
  if (std::memcmp(p, "NFCXXCK1", 8) != 0) return fail(cudaErrorInvalidKernelImage);
  uint64_t n, size;
  std::memcpy(&n, p + 8, 8);
  std::memcpy(&size, p + 16, 8);
  const std::string text(p + 24, n);
  if (text.rfind("arch hexagon\n", 0) == 0) {   // a module of the DSP's program, which is made at the first call that needs it
    if (!g_remote) g_remote = new Remote;
    if (g_remote->up) {
      std::fprintf(stderr, "nfcxx: a device image that is loaded after the first use of the DSP is not part of its program\n");
      return fail(cudaErrorNotSupported);
    }
    auto lib = std::make_unique<nfcxx_vk_library>();
    lib->remote = true;
    lib->object.assign(p + 24 + n, size);
    g_remote->libs.push_back(lib.get());
    *out = lib.release();
    return cudaSuccess;
  }
  if (text.rfind(std::string("arch ") + kArch + "\n", 0) != 0) {
    std::fprintf(stderr, "nfcxx: a device image for %s, on %s\n", text.substr(5, text.find('\n') - 5).c_str(), kArch);
    return fail(cudaErrorInvalidKernelImage);
  }
  // the shared object, loaded from memory; NFCXX_CPU_KEEP=DIR: from a file that stays there, which a profiler can read
  static int serial = 0;
  const char *keep = std::getenv("NFCXX_CPU_KEEP");
  const std::string file = keep && *keep ? std::string(keep) + "/nfcxx-kernels-" + std::to_string(getpid()) + "-" + std::to_string(serial++) + ".so" : "";
  const int fd = file.empty() ? memfd_create("nfcxx-kernels", MFD_CLOEXEC) : open(file.c_str(), O_CREAT | O_TRUNC | O_RDWR | O_CLOEXEC, 0755);
  if (fd < 0) return fail(cudaErrorInvalidKernelImage);
  const char *code = p + 24 + n;
  for (uint64_t done = 0; done < size;) {
    const ssize_t w = write(fd, code + done, size - done);
    if (w <= 0) { close(fd); return fail(cudaErrorInvalidKernelImage); }
    done += static_cast<uint64_t>(w);
  }
  auto lib = std::make_unique<nfcxx_vk_library>();
  // The descriptor stays open: the loader knows a library by its path, and a closed number would be the next image's.
  lib->handle = dlopen(file.empty() ? ("/proc/self/fd/" + std::to_string(fd)).c_str() : file.c_str(), RTLD_NOW | RTLD_LOCAL);
  lib->fd = fd;
  if (!lib->handle) { std::fprintf(stderr, "nfcxx: %s\n", dlerror()); return fail(cudaErrorInvalidKernelImage); }
  lib->mod = static_cast<const nfc_module *>(dlsym(lib->handle, "nfc_module_table"));
  if (!lib->mod || lib->mod->magic != NFC_MAGIC) return fail(cudaErrorInvalidKernelImage);
  for (uint32_t i = 0; i < lib->mod->nkernels; i++) {
    auto k = std::make_unique<nfcxx_vk_kernel>();
    k->name = lib->mod->kernels[i].name;
    k->k = &lib->mod->kernels[i];
    k->known = true;
    k->args_size = k->k->args_size;
    k->shared_size = k->k->shared_size;
    k->params.assign(k->k->params, k->k->params + 2 * k->k->nparams);
    k->lib = lib.get();
    named()[k.get()] = k.get();
    lib->kernels[k->name] = std::move(k);
  }
  *out = lib.release();
  return cudaSuccess;
}
void nfcxx_vk_register_kernel(const void *host, cudaKernel_t kernel) {
  Lock g(g_lock);
  named().emplace(host, kernel);
}
const char *nfcxx_vk_kernel_name(const void *func) {
  Lock g(g_lock);
  const auto *k = kernel_of(func);
  return k ? k->name.c_str() : nullptr;
}
cudaError_t cudaLibraryGetKernel(cudaKernel_t *k, cudaLibrary_t lib, const char *name) {
  Lock g(g_lock);
  auto it = lib->kernels.find(name);
  if (it == lib->kernels.end() && lib->remote && !g_remote->up) {   // known when the program is there
    auto made = std::make_unique<nfcxx_vk_kernel>();
    made->name = name;
    made->lib = lib;
    named()[made.get()] = made.get();
    it = lib->kernels.emplace(name, std::move(made)).first;
  }
  if (it == lib->kernels.end()) return fail(cudaErrorInvalidSymbol);
  named()[it->second.get()] = it->second.get();
  *k = it->second.get();
  return cudaSuccess;
}
cudaError_t cudaLibraryGetGlobal(void **address, size_t *bytes, cudaLibrary_t lib, const char *name) {
  Lock g(g_lock);
  if (lib->remote) {
    if (cudaError_t e = g_remote->connect()) return fail(e);
    auto it = lib->vars.find(name);
    if (it == lib->vars.end()) return fail(cudaErrorInvalidSymbol);
    if (address) *address = reinterpret_cast<void *>(static_cast<uintptr_t>(it->second.first));
    if (bytes) *bytes = it->second.second;
    return cudaSuccess;
  }
  for (uint32_t i = 0; i < lib->mod->nvars; i++) {
    if (std::strcmp(lib->mod->vars[i].name, name) != 0) continue;
    if (address) *address = lib->mod->globals + lib->mod->vars[i].off;
    if (bytes) *bytes = lib->mod->vars[i].size;
    return cudaSuccess;
  }
  return fail(cudaErrorInvalidSymbol);
}
cudaError_t cudaLibraryUnload(cudaLibrary_t lib) {
  Lock g(g_lock);
  for (auto it = named().begin(); it != named().end();) it = it->second->lib == lib ? named().erase(it) : std::next(it);
  if (lib->remote) return cudaSuccess;   // the program keeps it
  dlclose(lib->handle);
  close(lib->fd);
  delete lib;
  return cudaSuccess;
}

cudaError_t cudaFuncGetAttributes(cudaFuncAttributes *a, const void *func) {
  Lock g(g_lock);
  const auto *k = kernel_of(func);
  if (!k) return fail(cudaErrorInvalidDeviceFunction);
  if (k->lib->remote) if (cudaError_t e = g_remote->connect()) return fail(e);
  if (!k->known) return fail(cudaErrorInvalidDeviceFunction);
  *a = {};
  a->sharedSizeBytes = k->shared_size;
  a->maxThreadsPerBlock = 1024;
  a->maxDynamicSharedSizeBytes = 1 << 20;
  return cudaSuccess;
}
cudaError_t cudaKernelSetAttributeForDevice(cudaKernel_t, cudaFuncAttribute, int, int) { return cudaSuccess; }
cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessor(int *blocks, const void *func, int block_size, size_t) {
  Lock g(g_lock);
  if (!kernel_of(func)) return fail(cudaErrorInvalidDeviceFunction);
  if (block_size <= 0) return fail(cudaErrorInvalidValue);
  *blocks = std::max(1, 1024 / block_size);
  return cudaSuccess;
}
cudaError_t cudaLaunchKernelExC(const cudaLaunchConfig_t *cfg, const void *func, void **args) {
  Launch l;
  {
    Lock g(g_lock);
    for (unsigned i = 0; i < cfg->numAttrs; i++)   // the blocks of a launch run one after another on a worker
      if (cfg->attrs[i].id == cudaLaunchAttributeCooperative && cfg->attrs[i].val.cooperative) return fail(cudaErrorNotSupported);
    l.kernel = kernel_of(func);
    if (!l.kernel) return fail(cudaErrorInvalidDeviceFunction);
    if (l.kernel->lib->remote) if (cudaError_t e = g_remote->connect()) return fail(e);
    if (!l.kernel->known) {
      std::fprintf(stderr, "nfcxx: no device kernel %s in the program\n", l.kernel->name.c_str());
      return fail(cudaErrorInvalidDeviceFunction);
    }
    l.grid = cfg->gridDim;
    l.block = cfg->blockDim;
    l.smem = static_cast<uint32_t>(cfg->dynamicSmemBytes);
    pack(l, args);
    if (g_remote) return fail(g_remote->launch({&l}, ctx()->trace ? &ctx()->times : nullptr, ctx()->trace ? &ctx()->hand : nullptr));
  }
  return fail(ctx()->launch(l));
}
cudaError_t cudaLaunchKernel(const void *func, dim3 grid, dim3 block, void **args, size_t smem, cudaStream_t stream) {
  cudaLaunchConfig_t cfg{};
  cfg.gridDim = grid;
  cfg.blockDim = block;
  cfg.dynamicSmemBytes = smem;
  cfg.stream = stream;
  return cudaLaunchKernelExC(&cfg, func, args);
}
// lib/stdpar on a processor (scripts/stdpar-build.rb --target=cpu or hexagon): host memory that a DSP has a copy of at the same
// address (null where there is no DSP, whose kernels read the host's memory themselves), and a launch of a loop's kernel: `blocks`
// blocks of one thread with the body f (size bytes) and n as its arguments; `words` are the offsets in f of what may be a
// pointer. 0, an error, or 1: the loop is the host's, because the DSP is not there or the body points to host memory that the DSP
// has no copy of.
void *nfcxx_cpu_mirror_alloc(size_t bytes) {
  if (g_talking) return nullptr;
  Lock g(g_lock);
  Talking t;
  return g_remote && !g_ended ? g_remote->mirror_alloc(bytes) : nullptr;
}
int nfcxx_cpu_mirror_free(void *p) {
  Lock g(g_lock);
  Talking t;
  return g_remote && g_remote->mirror_free(p);
}
int nfcxx_cpu_mirror_launch2(const void *kernel, unsigned blocks, void *f, size_t size, size_t n, const unsigned *words, size_t count, unsigned flags) {
  Launch l;
  {
    Lock g(g_lock);
    if (g_ended) return 1;
    Talking t;
    l.kernel = kernel_of(kernel);
    if (!l.kernel) return cudaErrorInvalidDeviceFunction;
    if (flags & 0x200) {
      // (a function of the host is not one of the module's: it has no thread argument, and a DSP has none of the host's code)
      if (g_trace > 1) std::fprintf(stderr, "nfcxx-cpu: %s: it calls through a pointer, which may lead to a function of the host\n", l.kernel->name.c_str());
      return 1;
    }
    if (l.kernel->lib->remote) {
      if (g_remote->dead) return 1;
      if (g_remote->connect() != cudaSuccess) { g_remote->dead = true; return 1; }
    }
    if (!l.kernel->known) return cudaErrorInvalidDeviceFunction;
    l.grid = dim3{blocks, 1, 1};
    l.block = dim3{1, 1, 1};
    void *args[2] = {f, &n};
    pack(l, args);
    if (g_remote) return g_remote->mirror_launch(l, f, size, words, count, flags);
  }
  return ctx()->launch(l);
}
// (a program built before the flags: addresses at multiples of 8 bytes, and a kernel that may store them)
int nfcxx_cpu_mirror_launch(const void *kernel, unsigned blocks, void *f, size_t size, size_t n, const unsigned *words, size_t count) {
  return nfcxx_cpu_mirror_launch2(kernel, blocks, f, size, n, words, count, 8 | 0x100);
}
cudaError_t cudaLaunchCooperativeKernel(const void *, dim3, dim3, void **, size_t, cudaStream_t) { return fail(cudaErrorNotSupported); }

cudaError_t cudaGraphCreate(cudaGraph_t *g, unsigned int) { *g = new nfcxx_vk_graph; return cudaSuccess; }
cudaError_t cudaGraphDestroy(cudaGraph_t g) { delete g; return cudaSuccess; }
static cudaError_t node_launch(Launch &l, const cudaKernelNodeParams *p) {
  Lock g(g_lock);
  nfcxx_vk_kernel *k = kernel_of(p->func);
  if (!k) return fail(cudaErrorInvalidDeviceFunction);
  if (k->lib->remote) if (cudaError_t e = g_remote->connect()) return fail(e);
  if (!k->known) return fail(cudaErrorInvalidDeviceFunction);
  l.kernel = k;
  l.grid = p->gridDim;
  l.block = p->blockDim;
  l.smem = p->sharedMemBytes;
  pack(l, p->kernelParams);
  return cudaSuccess;
}
cudaError_t cudaGraphAddKernelNode(cudaGraphNode_t *node, cudaGraph_t g, const cudaGraphNode_t *, size_t, const cudaKernelNodeParams *p) {
  auto made = std::make_unique<nfcxx_vk_node>();
  if (cudaError_t e = node_launch(made->launch, p)) return e;
  g->nodes.push_back(std::move(made));
  *node = g->nodes.back().get();
  return cudaSuccess;
}
cudaError_t cudaGraphKernelNodeSetParams(cudaGraphNode_t node, const cudaKernelNodeParams *p) { return node_launch(node->launch, p); }
cudaError_t cudaGraphKernelNodeSetAttribute(cudaGraphNode_t, cudaKernelNodeAttributeID, const cudaKernelNodeAttrValue *) { return cudaSuccess; }
cudaError_t cudaGraphInstantiate(cudaGraphExec_t *exec, cudaGraph_t g, unsigned int) {
  // a node is added after the ones it names, so the order of the nodes is one of the orders to run them in
  auto x = std::make_unique<nfcxx_vk_exec>();
  for (const auto &n : g->nodes) {
    x->index[n.get()] = x->launches.size();
    x->launches.push_back(n->launch);
  }
  *exec = x.release();
  return cudaSuccess;
}
cudaError_t cudaGraphExecKernelNodeSetParams(cudaGraphExec_t exec, cudaGraphNode_t node, const cudaKernelNodeParams *p) {
  auto it = exec->index.find(node);
  if (it == exec->index.end()) return fail(cudaErrorInvalidValue);
  return node_launch(exec->launches[it->second], p);
}
cudaError_t cudaGraphLaunch(cudaGraphExec_t exec, cudaStream_t) {
  if (g_remote) {
    Lock g(g_lock);
    std::vector<const Launch *> ls;
    for (const Launch &l : exec->launches) ls.push_back(&l);
    return fail(g_remote->launch(ls, ctx()->trace ? &ctx()->times : nullptr, ctx()->trace ? &ctx()->hand : nullptr));
  }
  for (const Launch &l : exec->launches)
    if (cudaError_t e = ctx()->launch(l)) return fail(e);
  return cudaSuccess;
}
cudaError_t cudaGraphExecDestroy(cudaGraphExec_t exec) { delete exec; return cudaSuccess; }


// The C library's calls that hand memory to the kernel, in front of the library's own (this runtime is linked before it): a
// system call on host memory that a DSP has a copy of fails with EFAULT where the program's own read or write would have
// brought the bytes back, or made the host's the newer ones. With no such memory they only pass on.
static void mirror_touch(const void *p, size_t n, bool write) {
  if (g_mirrored.load(std::memory_order_relaxed) == 0 || g_talking || !p) return;
  Lock g(g_lock);
  Talking t;
  if (g_remote && !g_ended) g_remote->touch(reinterpret_cast<uintptr_t>(p), n, write);
}
static void mirror_touch_all(const struct iovec *v, int count, bool write) {
  if (g_mirrored.load(std::memory_order_relaxed) == 0 || g_talking || !v) return;
  for (int i = 0; i < count; i++) mirror_touch(v[i].iov_base, v[i].iov_len, write);
}
#define NFC_NEXT(name) \
  static decltype(&name) next = reinterpret_cast<decltype(&name)>(dlsym(RTLD_NEXT, #name))
ssize_t read(int fd, void *p, size_t n) { NFC_NEXT(read); mirror_touch(p, n, true); return next(fd, p, n); }
ssize_t write(int fd, const void *p, size_t n) { NFC_NEXT(write); mirror_touch(p, n, false); return next(fd, p, n); }
ssize_t pread(int fd, void *p, size_t n, off_t at) { NFC_NEXT(pread); mirror_touch(p, n, true); return next(fd, p, n, at); }
ssize_t pwrite(int fd, const void *p, size_t n, off_t at) { NFC_NEXT(pwrite); mirror_touch(p, n, false); return next(fd, p, n, at); }
ssize_t pread64(int fd, void *p, size_t n, off64_t at) { NFC_NEXT(pread64); mirror_touch(p, n, true); return next(fd, p, n, at); }
ssize_t pwrite64(int fd, const void *p, size_t n, off64_t at) { NFC_NEXT(pwrite64); mirror_touch(p, n, false); return next(fd, p, n, at); }
ssize_t readv(int fd, const struct iovec *v, int count) { NFC_NEXT(readv); mirror_touch_all(v, count, true); return next(fd, v, count); }
ssize_t writev(int fd, const struct iovec *v, int count) { NFC_NEXT(writev); mirror_touch_all(v, count, false); return next(fd, v, count); }
ssize_t recv(int fd, void *p, size_t n, int flags) { NFC_NEXT(recv); mirror_touch(p, n, true); return next(fd, p, n, flags); }
ssize_t send(int fd, const void *p, size_t n, int flags) { NFC_NEXT(send); mirror_touch(p, n, false); return next(fd, p, n, flags); }
size_t fread(void *p, size_t size, size_t count, FILE *f) { NFC_NEXT(fread); mirror_touch(p, size * count, true); return next(p, size, count, f); }
size_t fwrite(const void *p, size_t size, size_t count, FILE *f) { NFC_NEXT(fwrite); mirror_touch(p, size * count, false); return next(p, size, count, f); }
size_t fread_unlocked(void *p, size_t size, size_t count, FILE *f) { NFC_NEXT(fread_unlocked); mirror_touch(p, size * count, true); return next(p, size, count, f); }
size_t fwrite_unlocked(const void *p, size_t size, size_t count, FILE *f) { NFC_NEXT(fwrite_unlocked); mirror_touch(p, size * count, false); return next(p, size, count, f); }
ssize_t preadv(int fd, const struct iovec *v, int count, off_t at) { NFC_NEXT(preadv); mirror_touch_all(v, count, true); return next(fd, v, count, at); }
ssize_t pwritev(int fd, const struct iovec *v, int count, off_t at) { NFC_NEXT(pwritev); mirror_touch_all(v, count, false); return next(fd, v, count, at); }
ssize_t preadv64(int fd, const struct iovec *v, int count, off64_t at) { NFC_NEXT(preadv64); mirror_touch_all(v, count, true); return next(fd, v, count, at); }
ssize_t pwritev64(int fd, const struct iovec *v, int count, off64_t at) { NFC_NEXT(pwritev64); mirror_touch_all(v, count, false); return next(fd, v, count, at); }
ssize_t recvfrom(int fd, void *p, size_t n, int flags, struct sockaddr *from, socklen_t *len) {
  NFC_NEXT(recvfrom); mirror_touch(p, n, true); return next(fd, p, n, flags, from, len);
}
ssize_t sendto(int fd, const void *p, size_t n, int flags, const struct sockaddr *to, socklen_t len) {
  NFC_NEXT(sendto); mirror_touch(p, n, false); return next(fd, p, n, flags, to, len);
}
ssize_t recvmsg(int fd, struct msghdr *m, int flags) { NFC_NEXT(recvmsg); if (m) mirror_touch_all(m->msg_iov, static_cast<int>(m->msg_iovlen), true); return next(fd, m, flags); }
ssize_t sendmsg(int fd, const struct msghdr *m, int flags) { NFC_NEXT(sendmsg); if (m) mirror_touch_all(m->msg_iov, static_cast<int>(m->msg_iovlen), false); return next(fd, m, flags); }
ssize_t getrandom(void *p, size_t n, unsigned flags) { NFC_NEXT(getrandom); mirror_touch(p, n, true); return next(p, n, flags); }
#undef NFC_NEXT
// (what a program built with _FORTIFY_SOURCE calls for the ones that fill memory)
ssize_t __read_chk(int fd, void *p, size_t n, size_t room) { if (n > room) std::abort(); return read(fd, p, n); }
ssize_t __pread_chk(int fd, void *p, size_t n, off_t at, size_t room) { if (n > room) std::abort(); return pread(fd, p, n, at); }
ssize_t __pread64_chk(int fd, void *p, size_t n, off64_t at, size_t room) { if (n > room) std::abort(); return pread64(fd, p, n, at); }
ssize_t __recv_chk(int fd, void *p, size_t n, size_t room, int flags) { if (n > room) std::abort(); return recv(fd, p, n, flags); }
size_t __fread_chk(void *p, size_t room, size_t size, size_t count, FILE *f) {
  if (size != 0 && count > room / size) std::abort();
  return fread(p, size, count, f);
}

}  // extern "C"
