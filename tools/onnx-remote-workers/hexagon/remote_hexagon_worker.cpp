// Hexagon cDSP runner for compiled `tghx-v65` / `tghx-v69` artifacts: standalone DSP programs that nfcxx's
// scripts/uopgen/targets/dsp_graph.rb emits (tools/hexagon-llm/common/compile_nfcxx.rb from ONNX, or a tinygrad-fork capture
// through tools/hexagon-llm/common/compile_v69.sh), behind onnx-remote-compiler or built directly.
//
// Moved from onnxsim (tools/onnx-remote/remote_hexagon_worker.cpp at onnxsim/onnxsim#2400, b5e0c853) into nfcxx with the skel
// it drives: build.sh here generates the FastRPC stub from the tg_graph.idl that dsp_graph.rb emits, so the stub and every
// program's skel come from one source. The wire protocol stays onnxsim's (3rd/onnx-remote-transport, the "Worker contract").
//
// Runs on the Arm side of a Snapdragon, Android or Linux (FastRPC to the cDSP, unsigned PD). Operations:
//   capabilities                     the runner manifest
//   load_compiled(id, artifact)      unpack, cache tg_graph_<id>.so, open it on the cDSP and upload the weights once
//   run_compiled(id, tensors)        ONNX inputs in graph order -> ONNX outputs in graph order (in their program.txt dtypes)
//                                    a recurrent-state input (program.txt "state") sent empty takes the previous run's output,
//                                    and that output comes back empty: after the first call the state stays on the phone.
//                                    In the first call, shape [0, 0] stands for a state of zeros
//   run_compiled(id, tensors, n)     n (an extra last input, int64 or float) runs of the whole program in one call, the recurrent
//                                    state looped back on the DSP after each: the non-state outputs come back with a leading
//                                    dimension n, the state outputs empty (capabilities "run_iterations": the most n)
//   unload(id)                       close one program, or all of them without an id. A skel built before tg_graph_close freed
//                                    its memory gives it back only when the last program is closed
//   run_compiled("a+b+...", tensors) a chain: runs a, then b, ... in one request. Each program gets the request's inputs, except
//                                    that input 0 is the previous program's output 0 (so the programs must agree on that
//                                    tensor's dtype and size). Returns the last program's outputs and every program's profile
//                                    events. It saves a transport round trip per program, e.g. for a model split into layer
//                                    groups (scripts/android/tinygrad_hexagon_bridge/plamo3/run_phone_spec.py --chain)
// An artifact is TGHX<arch>\0 (TGHXV65\0, TGHXV69\0, ...: the DSP arch the skel is built for; the container and the tg_graph ABI
// are the same), u32 file count, then per file u32 name length, name, u64 size, bytes: tg_graph.so (the skel), blob.bin (weights)
// and program.txt (the I/O contract; see tinygrad's examples/openpilot/dsp_graph_v65.py and examples/dsp_graph_onnx.py).
//
// FastRPC per-call overhead (each tg_graph_run): with the Arm CPUs free to enter deep idle while a program runs, the DSP's
// reply waits for a CPU to wake up (~1.3-1.7 ms exit latency on the Radxa Dragon Q8B). --rpc-latency asks libcdsprpc for a
// latency QoS on every program handle (DSPRPC_CONTROL_LATENCY; no root needed): pm (the default) = PM QoS while RPCs are
// active, adaptive = the driver predicts the completion, poll[:US] = the CPU polls for the reply, off. On the Q8B (PLaMo 3, four
// ~22 ms programs a pass) pm and adaptive took the overhead from 11.3 to 9.7 ms a pass; poll is refused (512) after the first
// handle and gained nothing. Pinning the worker and the IPCC interrupt to one CPU with deep idle off (root:
// nfcxx tools/hexagon-llm/common/board_low_latency.sh) takes it to 3.0 ms; with pm on top, 2.8.
// --rpcmem passes the input and output buffers as rpcmem (ION / dmabuf) buffers kept per program, which FastRPC maps instead of
// copying. Off by default: on the Q8B it saved nothing measurable for PLaMo 3's ~100 KB in / few KB out a call.
#include "remote_transport.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>

#include "remote.h"
#include "tg_graph.h"

using namespace onnx_remote;
namespace fs = std::filesystem;

namespace {

struct InputSpec { int onnx_index = 0; uint32_t dtype = 0; uint64_t bytes = 0; int slot = -1; };
struct OutputSpec { uint8_t dtype = 1; uint64_t elements = 0; std::vector<int64_t> shape; };
constexpr int kMaxIterations = 128;  // runs of a program in one run_compiled (tg_graph_run flags bits 24-30)

struct Program {
  int ncalls = 0, threads = 1;
  uint64_t output_bytes = 0, output_align = 1;  // each output starts at a multiple of output_align bytes
  std::vector<InputSpec> inputs;  // ONNX graph order
  std::vector<OutputSpec> outputs;
  std::vector<std::string> names;  // kernel name per call (program.txt "name"), for per-call profile events
  // recurrent state (program.txt "state <output> <input>": the output is the input's next value, e.g. next_state_img_q ->
  // state_img_q), in ascending output order: pair k is bit k of tg_graph_run's flags. The program loops each state output back into
  // its input on the DSP after every run, so a client can send such an input empty to mean "the value the last run produced" and
  // then gets that output back empty: the state crosses neither the transport nor FastRPC after the first call
  std::vector<std::pair<int, int>> states;  // (output index, input ONNX index)
  bool ran = false;  // a run has completed: the state on the DSP is valid
  remote_handle64 handle = 0;
  // rpcmem input / output buffers kept across runs (grown on demand)
  uint8_t* in_buf = nullptr; size_t in_cap = 0;
  uint8_t* out_buf = nullptr; size_t out_cap = 0;
  ~Program();
};

// rpcmem (libcdsprpc): ION / dmabuf buffers FastRPC passes to the DSP by mapping, not by copy
extern "C" {
void* rpcmem_alloc(int heapid, uint32_t flags, int size) __attribute__((weak));
void rpcmem_free(void* po) __attribute__((weak));
}
int kRpcmemHeapSystem = 25;   // RPCMEM_HEAP_ID_SYSTEM
uint32_t kRpcmemCached = 1;   // RPCMEM_DEFAULT_FLAGS
bool g_rpcmem = false;
// DSPRPC_CONTROL_LATENCY mode (enum remote_rpc_latency_flags) and latency (us; for RPC_POLL_QOS the polling time, max 10000)
uint32_t g_rpc_qos = RPC_PM_QOS, g_rpc_latency_us = 100;

uint8_t* rpc_buffer(uint8_t*& buf, size_t& cap, size_t need) {
  if (need <= cap && buf) return buf;
  if (buf) { rpcmem_free(buf); buf = nullptr; cap = 0; }
  const size_t n = std::max<size_t>((need + 4095) / 4096 * 4096, 4096);
  if (g_rpcmem && rpcmem_alloc && n <= 0x7fffffff) buf = static_cast<uint8_t*>(rpcmem_alloc(kRpcmemHeapSystem, kRpcmemCached, static_cast<int>(n)));
  if (buf) cap = n;
  return buf;
}

Program::~Program() {
  if (in_buf) rpcmem_free(in_buf);
  if (out_buf) rpcmem_free(out_buf);
}

fs::path g_cache_dir = "/data/local/tmp/onnx-remote-hexagon";
int g_threads_override = 0;
std::map<std::string, std::unique_ptr<Program>> g_programs;

// The kernel frees the DSP process's heap (the weights) when its last program is closed. When the worker dies while a FastRPC call
// is under way, and libcdsprpc's listener thread always has one, the driver keeps that heap until the DSP restarts: after one
// killed worker, a second 1.4 GB block no longer fits in the DSP's 32-bit address space until a reboot. Hence the orderly
// shutdown in main (SIGKILL still leaks).
void allow_unsigned() {  // before the first open of a DSP process
  remote_rpc_control_unsigned_module um = {CDSP_DOMAIN_ID, 1};
  remote_session_control(DSPRPC_CONTROL_UNSIGNED_MODULE, &um, sizeof(um));
}

// Close one program, or every one when id is empty; returns how many
size_t unload(const std::string& id) {
  size_t n = 0;
  for (auto it = g_programs.begin(); it != g_programs.end();) {
    if (!id.empty() && it->first != id) { ++it; continue; }
    const int rc = tg_graph_close(it->second->handle);
    if (rc) std::cerr << "closing " << it->first << " failed: " << rc << '\n';
    it = g_programs.erase(it);
    ++n;
  }
  return n;
}

uint64_t now_us() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool valid_id(const std::string& id) {
  if (id.empty() || id.size() > kMaxArtifactIdBytes) return false;
  return std::all_of(id.begin(), id.end(), [](unsigned char c) {
    return std::isalnum(c) || c == '.' || c == '_' || c == '-';
  });
}

template <typename T> bool take(const std::vector<uint8_t>& b, size_t& at, T& v) {
  if (at + sizeof(T) > b.size()) return false;
  std::memcpy(&v, b.data() + at, sizeof(T));  // little-endian on every Android target
  at += sizeof(T);
  return true;
}

bool unpack(const std::vector<uint8_t>& artifact, std::map<std::string, std::pair<size_t, size_t>>& files, std::string& error) {
  // TGHXV<two digits>\0: the arch only tells which cDSPs can load the skel (a too-new one fails at FastRPC open)
  const uint8_t* m = artifact.data();
  size_t at = 8;
  uint32_t count = 0;
  if (artifact.size() < 12 || std::memcmp(m, "TGHXV", 5) != 0 || !std::isdigit(m[5]) || !std::isdigit(m[6]) || m[7] != 0 ||
      !take(artifact, at, count) || count > 16) {
    error = "not a tghx artifact";
    return false;
  }
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t name_len = 0;
    uint64_t size = 0;
    if (!take(artifact, at, name_len) || name_len > 64 || at + name_len > artifact.size()) { error = "truncated artifact"; return false; }
    std::string name(reinterpret_cast<const char*>(artifact.data() + at), name_len);
    at += name_len;
    if (!take(artifact, at, size) || size > artifact.size() - at) { error = "truncated artifact"; return false; }
    files[name] = {at, static_cast<size_t>(size)};
    at += static_cast<size_t>(size);
  }
  for (const char* need : {"tg_graph.so", "blob.bin", "program.txt"})
    if (!files.count(need)) { error = std::string("artifact lacks ") + need; return false; }
  return true;
}

bool parse_program(const std::string& text, Program& p, std::string& error) {
  std::istringstream lines(text);
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream f(line);
    std::string key;
    f >> key;
    if (key == "ncalls") f >> p.ncalls;
    else if (key == "threads") f >> p.threads;
    else if (key == "output_bytes") f >> p.output_bytes;
    else if (key == "output_align") f >> p.output_align;
    else if (key == "input") {
      InputSpec s;
      f >> s.onnx_index >> s.dtype >> s.bytes >> s.slot;
      p.inputs.push_back(s);
    } else if (key == "output") {
      OutputSpec o;
      uint32_t dtype = 0;
      f >> dtype >> o.elements;
      for (int64_t d; f >> d;) o.shape.push_back(d);
      if (dtype > 255 || dtype_bytes(static_cast<uint8_t>(dtype)) == 0) { error = "unsupported program output dtype"; return false; }
      o.dtype = static_cast<uint8_t>(dtype);
      p.outputs.push_back(o);
    } else if (key == "state") {
      int o = -1, i = -1;
      f >> o >> i;
      p.states.emplace_back(o, i);
    } else if (key == "name") {
      size_t i = 0;
      std::string name;
      f >> i >> name;
      if (i < 100000) { if (p.names.size() <= i) p.names.resize(i + 1); p.names[i] = name; }
    } else if (!key.empty()) { error = "unknown program record: " + key; return false; }
  }
  uint64_t total = 0;
  if (p.output_align == 0) { error = "inconsistent program.txt"; return false; }
  for (const auto& o : p.outputs) total = (total + o.elements * dtype_bytes(o.dtype) + p.output_align - 1) / p.output_align * p.output_align;
  if (p.ncalls <= 0 || p.outputs.empty() || total != p.output_bytes) { error = "inconsistent program.txt"; return false; }
  for (const auto& [o, idx] : p.states) {
    const int i = idx;  // (a structured binding can't be captured in C++17)
    const auto in = std::find_if(p.inputs.begin(), p.inputs.end(), [&](const InputSpec& s) { return s.onnx_index == i; });
    if (o < 0 || o >= static_cast<int>(p.outputs.size()) || in == p.inputs.end() || in->dtype != p.outputs[o].dtype ||
        in->bytes != p.outputs[o].elements * dtype_bytes(p.outputs[o].dtype)) { error = "inconsistent program.txt state"; return false; }
  }
  return true;
}

// Load (or re-attach) one artifact: the skel goes to the cache dir, which is on ADSP_LIBRARY_PATH, under a per-artifact name so
// several programs can be resident in the PD at once.
bool load(const std::string& id, const std::vector<uint8_t>& artifact, Response& response) {
  if (!valid_id(id)) { response.error = "invalid artifact id"; return false; }
  if (g_programs.count(id)) return true;
  std::map<std::string, std::pair<size_t, size_t>> files;
  if (!unpack(artifact, files, response.error)) return false;
  auto program = std::make_unique<Program>();
  const auto& [ptxt, ntxt] = files["program.txt"];
  if (!parse_program(std::string(reinterpret_cast<const char*>(artifact.data() + ptxt), ntxt), *program, response.error)) return false;
  std::error_code ec;
  fs::create_directories(g_cache_dir, ec);
  const std::string so_name = "tg_graph_" + id + ".so";
  {
    const auto& [off, n] = files["tg_graph.so"];
    std::ofstream so(g_cache_dir / so_name, std::ios::binary | std::ios::trunc);
    so.write(reinterpret_cast<const char*>(artifact.data() + off), static_cast<std::streamsize>(n));
    if (!so) { response.error = "cannot write the skel to the cache dir"; return false; }
  }
  const std::string uri = "file:///" + so_name + "?tg_graph_skel_handle_invoke&_modver=1.0&_dom=cdsp";
  const size_t boff = files["blob.bin"].first, bn = files["blob.bin"].second;  // (plain locals: the lambda below captures them)
  constexpr size_t kChunk = 8u << 20;  // well under FastRPC's per-buffer limit
  // Open the skel and upload the weights. The DSP's unsigned PD has room for a few hundred MB, and every loaded program keeps its
  // weights there: when a load fails while others are loaded, evict them (they re-attach from the client's artifact on their
  // next load_compiled) and try once more.
  auto attempt = [&]() -> int {
    if (g_programs.empty()) allow_unsigned();
    int rc = tg_graph_open(uri.c_str(), &program->handle);
    if (rc) { response.error = "FastRPC open of " + so_name + " failed: " + std::to_string(rc); return rc; }
    if (g_rpc_qos != RPC_DISABLE_QOS) {
      remote_rpc_control_latency lat = {g_rpc_qos, g_rpc_latency_us};
      const int qrc = remote_handle64_control(program->handle, DSPRPC_CONTROL_LATENCY, &lat, sizeof(lat));
      if (qrc) std::cerr << "DSPRPC_CONTROL_LATENCY (" << g_rpc_qos << ", " << g_rpc_latency_us << " us) on " << so_name
                         << " failed: " << qrc << '\n';
    }
    for (size_t at = 0; at < bn || at == 0; at += kChunk) {
      const size_t n = std::min(kChunk, bn - at);
      rc = tg_graph_load(program->handle, static_cast<int>(at), static_cast<int>(bn), artifact.data() + boff + at, static_cast<int>(n));
      if (rc) { tg_graph_close(program->handle); response.error = "weight upload failed: " + std::to_string(rc); return rc; }
      if (bn == 0) break;
    }
    // a run of no calls: takes the buffers and starts the threads, so that a DSP that has run out of either says so here
    uint64 t = 0;
    const int threads = g_threads_override > 0 ? g_threads_override : program->threads;
    rc = tg_graph_run(program->handle, 1, 0, threads, 0, nullptr, 0, nullptr, 0, &t, 1);
    if (rc) {
      tg_graph_close(program->handle);
      response.error = id + " does not start on the DSP: " + std::to_string(rc) + ", with " + std::to_string(g_programs.size()) +
                       " other programs loaded (out of memory or threads?)";
    }
    return rc;
  };
  int rc = attempt();
  if (rc && !g_programs.empty()) {
    std::cerr << response.error << "; unloading the others and trying again\n";
    unload("");
    rc = attempt();
  }
  if (rc) return false;
  response.error.clear();
  g_programs[id] = std::move(program);
  return true;
}

void profile(Response& r, const Request& q, const char* name, uint64_t start, uint64_t dur, const std::string& detail) {
  if (q.profiling != ProfilingLevel::Off) r.profile.push_back(ProfileEvent{name, "hexagon", start, dur, detail});
}

Response execute(const Request& request);

// run_compiled over "a+b+...": each program as its own run_compiled, output 0 fed forward as the next program's input 0
Response execute_chain(const Request& request) {
  Response response;
  response.request_id = request.request_id;
  std::vector<std::string> ids;
  for (size_t at = 0;;) {
    const size_t plus = request.artifact_id.find('+', at);
    ids.push_back(request.artifact_id.substr(at, plus == std::string::npos ? std::string::npos : plus - at));
    if (plus == std::string::npos) break;
    at = plus + 1;
  }
  if (!request.artifact.empty()) { response.error = "a chained run_compiled carries no artifact: load each program first"; return response; }
  if (request.inputs.empty()) { response.error = "a chained run_compiled needs input 0"; return response; }
  Request step = request;
  std::vector<ProfileEvent> events;
  // the transport carries at most kMaxProfileEvents: keep every per-program event, then the slowest calls of the whole chain
  auto trimmed = [&events]() {
    if (events.size() <= kMaxProfileEvents) return std::move(events);
    std::stable_partition(events.begin(), events.end(), [](const ProfileEvent& e) { return e.category != "hexagon_call"; });
    const auto calls = std::find_if(events.begin(), events.end(), [](const ProfileEvent& e) { return e.category == "hexagon_call"; });
    std::stable_sort(calls, events.end(), [](const ProfileEvent& a, const ProfileEvent& b) { return a.duration_us > b.duration_us; });
    events.resize(kMaxProfileEvents);
    return std::move(events);
  };
  for (size_t k = 0; k < ids.size(); ++k) {
    step.artifact_id = ids[k];
    Response r = execute(step);
    for (auto& e : r.profile) {
      e.detail = ids[k] + (e.detail.empty() ? "" : " " + e.detail);
      events.push_back(std::move(e));
    }
    if (!r.ok) { r.error = ids[k] + ": " + r.error; r.profile = trimmed(); return r; }
    if (k + 1 == ids.size()) { r.profile = trimmed(); return r; }
    if (r.outputs.empty() || (r.outputs[0].data.empty() && r.outputs[0].raw_data.empty())) {
      response.error = ids[k] + ": output 0 came back empty (a state output) and cannot feed the next program";
      return response;
    }
    step.inputs[0] = std::move(r.outputs[0]);
  }
  return response;
}

Response execute(const Request& request) {
  Response response;
  response.request_id = request.request_id;
  const uint64_t t0 = now_us();
  if (request.op == "capabilities") {
    response.ok = true;
    response.artifact_id = "hexagon-v65-runner";
    response.manifest =
        "{\"schema_version\":1,\"protocol\":\"" ONNX_REMOTE_PROTOCOL "\",\"protocol_version\":" ONNX_REMOTE_PROTOCOL_VERSION_STR ","
        "\"runner_id\":\"hexagon-v65-runner\",\"ready\":true,"
        "\"graph_execution\":false,\"supported_ops\":[\"load_compiled\",\"run_compiled\",\"unload\"],"
        "\"supported_dtypes\":[\"FLOAT\",\"UINT8\"],\"profiling\":true,"
        "\"artifact\":{\"format\":\"tghx-v65\",\"formats\":[\"tghx-v65\",\"tghx-v68\",\"tghx-v69\",\"tghx-v73\",\"tghx-v75\"],"
        "\"abi\":\"tg_graph-idl-1\"},\"run_iterations\":" + std::to_string(kMaxIterations) + "}";
    return response;
  }
  if (request.op == "unload") {
    const size_t n = unload(request.artifact_id);
    response.ok = true;
    response.artifact_id = request.artifact_id;
    response.manifest = "{\"schema_version\":1,\"unloaded\":" + std::to_string(n) + "}";
    return response;
  }
  if (request.op != "load_compiled" && request.op != "run_compiled") {
    response.error = "hexagon runner accepts capabilities/load_compiled/run_compiled/unload";
    return response;
  }
  if (!request.artifact.empty() || request.op == "load_compiled") {
    if (!load(request.artifact_id, request.artifact, response)) return response;
    profile(response, request, "hexagon_load", 0, now_us() - t0, request.artifact_id);
  }
  if (request.op == "load_compiled") { response.ok = true; response.artifact_id = request.artifact_id; return response; }
  if (request.artifact_id.find('+') != std::string::npos) return execute_chain(request);
  auto it = g_programs.find(request.artifact_id);
  if (it == g_programs.end()) { response.error = "compiled artifact is not attached: " + request.artifact_id; return response; }
  Program& p = *it->second;
  // run_compiled with one input more than the program has: the last is an iteration count n (int64 or float, one element):
  // the skel runs the whole program n times in this call (tg_graph_run flags bits 24-30 = n - 1), looping the recurrent state
  // back after each run; the reply has every non-state output with a leading dimension n (run order), the state outputs empty
  int iterations = 1;
  if (request.inputs.size() == p.inputs.size() + 1) {
    const Tensor& c = request.inputs.back();
    double v = -1;
    if (c.dtype == 1 && c.data.size() == 1) v = c.data[0];
    else if (c.dtype == 7 && c.raw_data.size() == 8) { int64_t x; std::memcpy(&x, c.raw_data.data(), 8); v = static_cast<double>(x); }
    if (!(v >= 1 && v <= kMaxIterations) || v != static_cast<double>(static_cast<int>(v))) {
      response.error = "iteration count (the extra last input) must be one int64 or float in 1.." + std::to_string(kMaxIterations);
      return response;
    }
    iterations = static_cast<int>(v);
  } else if (request.inputs.size() != p.inputs.size()) {
    response.error = "input count differs from the compiled model";
    return response;
  }
  // the program's input buffer: its used inputs in program slot order, each 128-byte aligned
  std::vector<const InputSpec*> by_slot;
  for (const auto& s : p.inputs) if (s.slot >= 0) by_slot.push_back(&s);
  std::sort(by_slot.begin(), by_slot.end(), [](const InputSpec* a, const InputSpec* b) { return a->slot < b->slot; });
  std::vector<uint8_t> packed;
  std::vector<bool> from_resident(request.inputs.size(), false);
  // bit k: state pair k's input is on the DSP; bit 16+k: its output slice stays there too. With more than 16 pairs (a whole
  // decoder: 2 caches a layer) the same two bits go per pair in a header at the front of the input instead (flags bit 23)
  int flags = 0;
  const bool state_header = p.states.size() > 16;
  std::vector<uint8_t> header(state_header ? (p.states.size() + 127) / 128 * 128 : 0, 0);
  auto mark = [&](size_t k, int out) {
    if (state_header) header[k] |= static_cast<uint8_t>(1 << out);
    else flags |= 1 << (out ? 16 + k : k);
  };
  for (size_t k = 0; k < p.states.size(); ++k) {
    const int i = p.states[k].second;
    const Tensor& t = request.inputs[static_cast<size_t>(i)];
    if (!t.data.empty() || !t.raw_data.empty()) continue;
    // shape [0, 0] before the first run: all zeros, which is what the skel's regions start as. Nothing is sent or mapped for it
    // (a decoder's caches three times over, in the DSP's 32-bit address space, are what a large program has no room for)
    if (!p.ran && t.shape != std::vector<int64_t>{0, 0}) {
      response.error = "state input " + std::to_string(i) + " sent empty but the program has not run yet: send it in full, or as shape [0, 0] for zeros";
      return response;
    }
    from_resident[static_cast<size_t>(i)] = true;
    mark(k, 0);
    mark(k, 1);
  }
  if (state_header) { flags |= 1 << 23; packed.resize(header.size()); }  // (filled in below, once the output marks are set)
  for (const InputSpec* s : by_slot) {
    if (from_resident[static_cast<size_t>(s->onnx_index)]) continue;  // not packed: the skel skips it too
    const Tensor& t = request.inputs[static_cast<size_t>(s->onnx_index)];
    const uint8_t* data = t.dtype == 1 ? reinterpret_cast<const uint8_t*>(t.data.data()) : t.raw_data.data();
    const size_t n = t.dtype == 1 ? t.data.size() * 4 : t.raw_data.size();
    if (t.dtype != s->dtype || n != s->bytes) {
      response.error = "input " + std::to_string(s->onnx_index) + " dtype/size differs from the compiled model";
      return response;
    }
    packed.insert(packed.end(), data, data + n);
    packed.resize((packed.size() + 127) / 128 * 128);
  }
  // the output without the state slices left on the DSP (each output's slot is its bytes rounded up to output_align)
  auto slot = [&](const OutputSpec& o) { return (o.elements * dtype_bytes(o.dtype) + p.output_align - 1) / p.output_align * p.output_align; };
  std::vector<bool> omit(p.outputs.size(), false);
  size_t out_bytes = 0;
  for (size_t k = 0; k < p.states.size(); ++k)
    if (from_resident[static_cast<size_t>(p.states[k].second)] || iterations > 1) {
      omit[static_cast<size_t>(p.states[k].first)] = true;
      mark(k, 1);
    }
  if (state_header) std::copy(header.begin(), header.end(), packed.begin());
  if (iterations > 1) flags |= (iterations - 1) << 24;
  for (size_t k = 0; k < p.outputs.size(); ++k) if (!omit[k]) out_bytes += slot(p.outputs[k]);
  const size_t run_bytes = out_bytes;  // one run's outputs
  out_bytes *= static_cast<size_t>(iterations);
  std::vector<uint8_t> out_heap;
  uint8_t* out = rpc_buffer(p.out_buf, p.out_cap, out_bytes);
  if (!out) { out_heap.resize(out_bytes); out = out_heap.data(); }
  const uint8_t* in = packed.data();
  if (!packed.empty() && rpc_buffer(p.in_buf, p.in_cap, packed.size())) {
    std::memcpy(p.in_buf, packed.data(), packed.size());
    in = p.in_buf;
  }
  const bool detailed = request.profiling == ProfilingLevel::Detailed;
  std::vector<uint64_t> times(detailed ? 1 + static_cast<size_t>(p.ncalls) : 1);
  const int threads = g_threads_override > 0 ? g_threads_override : p.threads;
  const uint64_t run0 = now_us();
  int rc = tg_graph_run(p.handle, 0, p.ncalls, threads, flags, in, static_cast<int>(packed.size()), out,
                        static_cast<int>(out_bytes), reinterpret_cast<uint64*>(times.data()), static_cast<int>(times.size()));
  if (rc) { response.error = "tg_graph_run failed: " + std::to_string(rc); return response; }
  p.ran = true;
  profile(response, request, "hexagon_run", run0 - t0, now_us() - run0,
          "dsp_us=" + std::to_string(times[0]) + " threads=" + std::to_string(threads));
  if (detailed) {
    // the transport carries at most kMaxProfileEvents events: send the slowest calls, not the first ones
    std::vector<int> order(p.ncalls);
    for (int i = 0; i < p.ncalls; ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return times[1 + a] > times[1 + b]; });
    const size_t room = kMaxProfileEvents - response.profile.size() - 1;
    for (size_t k = 0; k < order.size() && k < room; ++k) {
      const int i = order[k];
      if (times[1 + i] == 0) break;
      response.profile.push_back(ProfileEvent{"call_" + std::to_string(i), "hexagon_call", 0, times[1 + i],
                                              i < static_cast<int>(p.names.size()) ? p.names[i] : ""});
    }
  }
  size_t at = 0;
  std::vector<size_t> offsets(p.outputs.size(), 0);  // the returned outputs' bytes back to back, each in its own dtype
  for (size_t k = 0; k < p.outputs.size(); ++k) {
    if (omit[k]) continue;
    offsets[k] = at;
    at += slot(p.outputs[k]);
  }
  for (size_t k = 0; k < p.outputs.size(); ++k) {
    const auto& o = p.outputs[k];
    Tensor t;
    t.shape = o.shape;
    t.dtype = o.dtype;
    const size_t n = o.elements * dtype_bytes(o.dtype);
    if (omit[k]) {
      t.shape = {0};
    } else {
      if (iterations > 1) t.shape.insert(t.shape.begin(), iterations);
      if (o.dtype == 1) t.data.resize(o.elements * static_cast<size_t>(iterations));
      else t.raw_data.resize(n * static_cast<size_t>(iterations));
      uint8_t* dst = o.dtype == 1 ? reinterpret_cast<uint8_t*>(t.data.data()) : t.raw_data.data();
      for (int r = 0; r < iterations; ++r) std::memcpy(dst + static_cast<size_t>(r) * n, out + static_cast<size_t>(r) * run_bytes + offsets[k], n);
    }
    response.outputs.push_back(std::move(t));
  }
  response.ok = true;
  return response;
}

}  // namespace

int main(int argc, char** argv) {
  uint16_t port = 39520;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
    else if (a == "--cache-dir" && i + 1 < argc) g_cache_dir = argv[++i];
    else if (a == "--threads" && i + 1 < argc) g_threads_override = std::atoi(argv[++i]);
    else if (a == "--rpcmem") g_rpcmem = true;
    else if (a == "--no-rpcmem") g_rpcmem = false;
    else if (a == "--rpcmem-heap" && i + 1 < argc) kRpcmemHeapSystem = std::atoi(argv[++i]);
    else if (a == "--rpcmem-flags" && i + 1 < argc) kRpcmemCached = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
    else if (a == "--rpc-latency" && i + 1 < argc) {
      const std::string m = argv[++i];  // off | pm | adaptive | poll[:US]
      if (m == "off") g_rpc_qos = RPC_DISABLE_QOS;
      else if (m == "pm") g_rpc_qos = RPC_PM_QOS;
      else if (m == "adaptive") g_rpc_qos = RPC_ADAPTIVE_QOS;
      else if (m.rfind("poll", 0) == 0) {
        g_rpc_qos = RPC_POLL_QOS;
        g_rpc_latency_us = m.size() > 5 && m[4] == ':' ? static_cast<uint32_t>(std::strtoul(m.c_str() + 5, nullptr, 10)) : 10000;
      } else { std::cerr << "--rpc-latency: off, pm, adaptive or poll[:US]\n"; return 2; }
    } else {
      std::cout << "usage: onnx-remote-hexagon-worker [--port PORT] [--cache-dir DIR] [--threads N] [--rpc-latency off|pm|adaptive|poll[:US]]"
                   " [--rpcmem]\n";
      return a == "--help" ? 0 : 2;
    }
  }
  std::error_code ec;
  fs::create_directories(g_cache_dir, ec);
  g_cache_dir = fs::absolute(g_cache_dir);
  // the cDSP loader finds tg_graph_<id>.so through ADSP_LIBRARY_PATH; set before the first FastRPC call
  std::string path = g_cache_dir.string();
  if (const char* old = std::getenv("ADSP_LIBRARY_PATH")) path += std::string(";") + old;
  setenv("ADSP_LIBRARY_PATH", path.c_str(), 1);
  std::signal(SIGPIPE, SIG_IGN);
  // SIGTERM / SIGINT: finish the request under way, unload, exit (see allow_unsigned). They are blocked in every thread, FastRPC's
  // too, so that none interrupts a FastRPC call, and taken by one thread that wakes the main one through its sockets.
  sigset_t stop_signals;
  sigemptyset(&stop_signals);
  sigaddset(&stop_signals, SIGTERM);
  sigaddset(&stop_signals, SIGINT);
  pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);
  const int listener = listen_tcp(port);
  if (listener < 0) { std::cerr << "listen failed: " << std::strerror(errno) << '\n'; return 1; }
  std::cerr << "onnx-remote-hexagon-worker listening on " << port << ", cache " << g_cache_dir << '\n';
  // A connection may carry several requests one after another (onnx_remote_client's keepalive): a fresh TCP connection per
  // decode pass restarted slow start for each ~0.6 MB exchange, 10-14 ms per pass on the Q8B over the network. Clients that
  // close after one response are served as before. The worker is single-threaded, so it waits at most kKeepAliveMs for the
  // next request on a connection before it goes back to accept() for other clients.
  constexpr int kKeepAliveMs = 2000;
  static std::atomic<bool> stop{false};
  static std::atomic<int> connection{-1};
  std::thread([stop_signals, listener] {
    int sig = 0;
    sigwait(&stop_signals, &sig);
    stop = true;
    shutdown(listener, SHUT_RDWR);
    const int fd = connection;
    if (fd >= 0) shutdown(fd, SHUT_RD);  // (a reply being sent still goes out)
  }).detach();
  while (!stop) {
    const int fd = accept_tcp(listener);
    if (fd < 0) continue;
    connection = fd;
    if (stop) shutdown(fd, SHUT_RD);
    for (bool first = true;; first = false) {
      if (!first && !wait_readable(fd, kKeepAliveMs)) break;
      Request request;
      Response response;
      std::string error;
      if (!receive_request(fd, request, error)) {
        if (!first) break;  // the client closed the connection (or sent garbage after a served request): done with it
        response.error = error;
      } else {
        response = execute(request);
      }
      if (!response.ok && response.error.empty()) response.error = "hexagon runner failed";
      if (!send_response(fd, response, error) || !response.ok) break;
    }
    connection = -1;
    close_socket(fd);
  }
  unload("");
  return 0;
}
