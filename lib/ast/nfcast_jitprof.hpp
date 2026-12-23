// nfcast JIT profile: a sampling profiler of the machine code of the loop JIT (nfcast_jit.hpp), per instruction (docs/notes/ast.md,
// "JIT profile"). Opt-in, built in, with no dependency: a CPU-time timer of the thread that runs the loops sends it SIGPROF about a
// thousand times a second; the handler reads the instruction pointer the signal interrupted and, when it is inside the code of a
// compiled loop, counts one sample at that byte of the loop's code. At the end a report names each loop, its samples, and its
// instructions (their bytes, the Lua line each does the work of, and their samples), so the hot instructions of a loop can be read
// off. The idea is that of a JVM agent that samples the instructions of JIT-compiled methods; nothing of its code is used here.
//
// Switched on by the environment (NFCAST_JIT_PROFILE=1, or =<hz>, read when the first loop is compiled; the report is written at exit)
// or by start() (the test driver's --jit-profile, tests/ast/jit.cpp). x86-64 Linux only, like the JIT: elsewhere available() is
// false, start() fails, every other function does nothing and the report says that the profiler is not available.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "nfcast_jit.hpp"

namespace nfcast {
namespace jit {

struct Code;

// The two hooks of the JIT (nfcast_jit.cpp): a loop's code is registered right after it is mapped read and execute, and unregistered
// in Code::~Code before it is unmapped. Both do nothing while the profiler is off; the first registration reads NFCAST_JIT_PROFILE
// (see enable_from_env). An unregistered code keeps its samples: the profiler keeps the record, with a copy of the bytes, for the report.
void prof_register(Code& c);
void prof_unregister(Code& c);

// The hooks of the counters (Code::counts): compile() asks count::enabled() whether to put them in, and registers the code once it is
// mapped; Code::~Code unregisters it, which keeps its counts.
void count_register(Code& c);
void count_unregister(Code& c);
// Bytes that the interpreter's run of a deopted unit reads and writes and the code had not counted (Code::Site::redo_lb, redo_sb).
void count_redo(const Code& c, int line, std::uint32_t lb, std::uint32_t sb);
// Bytes the code counted that the interpreter's run of a unit now counts again (Code::Site::seen), for a merged run.
void count_replayed(const Code& c, const std::vector<Code::LineBytes>& seen);

// Exact counts of the loops' instructions (docs/notes/ast.md, "JIT counts"): a counter per straight run of the machine code, so each
// instruction's count is known, and with the encoder's lines the instructions retired (Ir) per Lua line, as callgrind would count them
// in the code. Switched on by the environment, read when the first loop is compiled:
//  - NFCAST_JIT_COUNT=FILE: the counts are written at exit to FILE in callgrind's format ("%p" in the name is the process id): a
//    function per loop (its Code::symbol), its Lua lines, and its calls of the interpreter's helpers. callgrind_annotate reads it.
//    Its events are those of the interpreters' line counts (Ir Dlb Dsb ...): the bytes are the guest's, 16 a table element or global.
//  - NFCXX_PROFILE_IR=FILE in a program built with `nfcxx --profile-ir` (the runtime of lib/prof/nfcxx_ir.c is linked in): the loops
//    are registered with that runtime and are in its file with the program's own functions (docs/notes/profile-ir.md).
// The loops compiled while it is off have no counters and cost nothing.
namespace count {

// True when the loops compiled now get counters: the environment asked for them (read once), or enable() did.
bool enabled();

// A merged count run: a count build (-DNFCAST_COUNT_NODES) with both NFCAST_COUNT_LINES and NFCAST_JIT_COUNT set. The JIT takes
// loops over beside the line counts, and the NFCAST_COUNT_LINES file has the whole run: the interpreter's figures, the loops'
// bytes added to their lines, and their machine instructions as a separate event, Mi.
bool merged();

// Counting on for the loops compiled from now on; the file is written at exit when PATH is not empty. For the tests.
void enable(const std::string& path);

// The counts so far, per loop (registered since the last reset(), live or freed, in the order they were compiled).
struct LoopCounts {
  std::string name, symbol, chunk;
  bool freed = false;
  std::uint32_t nseg = 0, flag_safe = 0;     // segments, and the updates made without touching the flags
  std::uint64_t ir = 0;                      // the loop's instructions retired (not the counters')
  std::map<int, std::uint64_t> line_ir;      // per Lua line
  // The bytes of table elements and globals read and written, with the interpreters' sizes (16 per value), not the machine's.
  std::uint64_t load_bytes = 0, store_bytes = 0;
  std::map<int, std::pair<std::uint64_t, std::uint64_t>> line_bytes;  // per Lua line: {read, written}; the lines that have some
  std::vector<std::uint64_t> insn_counts;    // per instruction of the loop (Code::count_insns' order): how often it ran
  std::vector<std::uint32_t> insn_offsets;   // their offsets in the code
  std::vector<int> insn_lines;               // their Lua lines
};
void for_each(const std::function<void(const LoopCounts&)>& f);

// Writes the callgrind file to PATH ("%p": the process id). False when it cannot be written.
bool write(const std::string& path);

// Forgets the freed loops and zeroes the counters of the live ones. For the tests.
void reset();

}  // namespace count

namespace prof {

constexpr int kDefaultHz = 997;  // a prime near 1 kHz, so that the samples do not beat with a loop whose period divides a millisecond

// True on x86-64 Linux (the hosts of the JIT).
bool available();

// Starts sampling at HZ samples a second of CPU time of the calling thread (and of every other thread that later compiles a loop):
// installs the SIGPROF handler and arms the thread's timer. The loops compiled from now on are profiled; one compiled before is not
// (its code was not registered). False when the profiler is not available or the handler or the timer could not be set up.
// Starting it again while it runs only arms the calling thread's timer.
bool start(int hz = kDefaultHz);

// Stops sampling: disarms the timers and puts the previous SIGPROF handler back. The samples are kept (report() still shows them).
void stop();

bool running();

// Reads NFCAST_JIT_PROFILE (once per process): when it is set to something other than "0" the profiler starts (its value is the rate
// when it is a number of 2 or more, else kDefaultHz) and the report is written at exit (std::atexit, write_report). True when it
// started the profiler. Called by the first prof_register, so that a program needs no change to be profiled.
bool enable_from_env();

// The samples so far: all of them, those inside the code of a loop, and the rest (the interpreter, the helpers the code calls, the
// library). TOTAL is IN_JIT + OUTSIDE.
struct Totals {
  std::uint64_t total = 0, in_jit = 0, outside = 0;
};
Totals totals();

// The samples of the loops whose name contains NAME (Code::name, "for loop at test:3 in main chunk"), live or freed.
std::uint64_t samples_of(const std::string& name);

// The profile as data, for an exporter (a profile file, a database): every loop registered since the last reset(), live or freed, in
// the order they were registered, with its instructions. Works after the sampling stopped (and at exit). F is called outside the
// profiler's lock, on copies, so it may call the profiler. The totals (samples in the loops, all samples) are totals().
struct Insn {
  std::uint32_t offset = 0;  // in the code
  std::uint32_t length = 0;  // bytes
  int line = 0;              // the Lua line it does the work of (Code::pc_lines), 0 when none is known
  std::uint64_t samples = 0;
};
struct RegionProfile {
  std::string name;  // Code::name
  std::string symbol;  // Code::symbol ("nfcast_jit:<chunk>:<line>:<kind>"), the name perf and lib/prof know it by
  unsigned seq = 0;  // 1 for the first loop registered, then 2, ... (two loops may have one name: a loop compiled again)
  bool freed = false;  // its Code is gone (the bytes are the copy made at registration)
  std::uint64_t samples = 0;
  std::vector<std::uint8_t> bytes;  // the code (Code::code_bytes of them)
  std::vector<Insn> insns;          // ascending, covering the bytes
};
void for_each_profile(const std::function<void(const RegionProfile&)>& f);

// The report. CONTEXT: the instructions shown are those with samples and CONTEXT instructions before and after each, a negative
// CONTEXT shows them all. DISASM: when objdump is on the PATH, each instruction is also shown as objdump decodes it (the bytes are
// written to a temporary file for it; a line says so if objdump splits the code at other offsets than the encoder's marks); without
// objdump the column is left out. ALL: the loops without samples are shown too, with every instruction (else they are only named).
struct ReportOptions {
  int context = 2;
  bool disasm = false;
  bool all = false;
};
std::string report(const ReportOptions& o);
// With the options of the environment: NFCAST_JIT_PROFILE_CONTEXT=<n> (or "all"), NFCAST_JIT_PROFILE_DISASM=1, NFCAST_JIT_PROFILE_ALL=1.
std::string report();

// Writes report() to the file NFCAST_JIT_PROFILE_OUT names, or to stderr when it is unset (stops the profiler first).
void write_report();

// Forgets every sample and every freed loop (the loops still registered stay, with no samples). For the tests.
void reset();

}  // namespace prof
}  // namespace jit
}  // namespace nfcast
