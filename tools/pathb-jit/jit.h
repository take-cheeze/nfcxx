// The parts of pathb-jit (pathb-jit.h).
#pragma once
#include <pthread.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined __APPLE__ && !defined PATHB_JIT_MACHO
#define PATHB_JIT_MACHO
#endif
#include "elf-types.h"

namespace pjit {

struct Failed : std::runtime_error {
  using std::runtime_error::runtime_error;
};

constexpr int MaxSites = 16;   // the indirect calls of a function whose callees are recorded

// load: the unit's calls cannot read the slots (Config::slotcalls); without that it may load.
struct NoSlotCalls : Failed {
  using Failed::Failed;
};

// ---- compile.cpp: IL to objects

struct Object {
  std::string elf;
  uint32_t unit = 0;       // whose local symbols it can name
  bool text = false;       // of inline asm: its code was not written for this loader
};
struct Startup {
  bool fini;
  int prio;
  uint32_t unit;
  std::string sym;
};
struct Alias {
  uint32_t unit;
  std::string name, target;
};
struct Unit {
  std::string name, text;
};
// What the comments `# pathb-...` of the units ask for.
struct Marks {
  std::vector<Startup> startup;
  std::vector<Alias> alias;
  std::unordered_map<std::string_view, bool> weak;      // names of the units' texts
  std::vector<std::pair<uint32_t, std::string>> texts;  // assembly
  std::vector<std::pair<uint32_t, std::string>> objects;   // of another compiler
};
void marks(const std::vector<Unit> &units, Marks &m);   // may throw Failed, as does the next one
#if defined PATHB_JIT_MACHO
std::string elf_of(const std::string &object);   // macho.cpp
#else
inline const std::string &elf_of(const std::string &object) { return object; }
#endif
// What changes the code that is made of a unit: the code cache's key has it.
struct Config {
  bool slots = false;      // the exported functions of a unit are reached through a slot each (pathb_jit_slots)
  bool all = false;        // and those that are not exported (pathb_jit_slots with 2): their symbols are hidden ones, which the loader keeps in the unit
  bool slotcalls = false;  // and a call of one in its unit reads the slot itself
  long long profile = 0;   // not 0: each function counts its entries down from this (pathb_jit_profile)
  bool loops = false;      // and the ends of its loops, with the test there too
  bool sites = false;      // and it records the callees of its indirect calls
  bool osr = false;        // with loops: the count is tested at the start of a loop's round, where the frame can go over to new code (pathb_jit_osr)
  std::string key() const {
    return std::string(slots ? all ? "allslots " : "slots " : "") + (slotcalls ? "slotcalls " : "") +
           (profile ? "profile " + std::to_string(profile) + (loops ? " loops " : " ") + (sites ? "sites " : "") + (loops && osr ? "osr " : "") : "");
  }
};
std::vector<Object> compile(const std::vector<Unit> &units, const Marks &m, int threads, size_t *functions, const Config &cfg);

// A function compiled again (pathb_jit_tier).
struct Tier {
  std::string function;                  // as its symbol is
  size_t size = 0;                       // a function of the unit with at most so many instructions and blocks is inlined
  // by the profile's site: the names of the one callee that it saw, sorted (an alias, or an assembler's name of a section's start, is a name of the
  // same address: the one that the unit has a function of counts), or none
  std::vector<std::vector<std::string>> sites;
  std::vector<std::string> changed;      // the unit's exported functions whose code is not what the unit says (not inlined)
  size_t calls = 0, guards = 0;          // what was done: calls inlined, and sites that got a test and the callee inlined
  std::vector<std::string> inlined;      // the exported functions among the inlined ones
  // pathb_jit_osr: not the function but its continuation at the block BLOCK (osr.cpp), a function of the unit alone under the name SYMBOL
  int32_t block = -1;
  bool self = false;                     // the function, if it is exported and has a slot, still has the code that the unit says
  std::string symbol;
  std::string key(const Config &cfg) const;   // all of the above that the code depends on besides the unit's text: the code cache's
};
// What is read of a unit's text once for all of its functions that are compiled again. The names are the text's.
struct Source {
  struct Scanned;
  std::shared_ptr<const Scanned> scan;
  std::vector<std::string> exported;     // the symbols of its exported functions
  std::unordered_map<std::string_view, bool> weak;   // Marks::weak
  std::string digest;                    // of the text, for the code cache's keys
};
Source source(const Unit &u);
Object tier(const Unit &u, const Source &s, Tier &t, const Config &cfg);

// ---- inline.cpp (on tools/pathb-cg's form of a function, cg::Fn, as its parser leaves it)

}  // namespace pjit
namespace cg {
struct Module;
struct Fn;
using Ref = int32_t;
}
namespace pjit {
size_t inline_size(const cg::Fn &f);
bool inline_callee(const cg::Module &m, const cg::Fn &c);
bool inline_call(cg::Fn &f, int32_t at, size_t k, const cg::Fn &c, int32_t *first, int32_t *last);
int32_t guard_call(cg::Fn &f, int32_t at, size_t k, int32_t target);
void redefine(cg::Fn &f);
int32_t cut(cg::Fn &f, int32_t at, size_t k);

// ---- osr.cpp

constexpr size_t OsrMost = 256;         // more live temporaries than these at a block: no frame leaves there
struct OsrPlan {
  std::vector<int32_t> heads;           // the blocks that a jump goes back to, in the order of the blocks
  std::vector<std::vector<cg::Ref>> live;   // of each: the temporaries that are live behind its phis, by number: the buffer has 8 bytes for each
  std::vector<char> can;                // of each: whether a frame can leave there
};
void loop_ends(const cg::Fn &f, std::vector<char> &back, std::vector<char> &head);
const char *osr_plan(const cg::Module &m, const cg::Fn &f, OsrPlan &p);   // null, or why no frame of the function can leave it
std::string osr_name(const std::string &function, int32_t block);
void osr_continuation(cg::Fn &f, const OsrPlan &p, size_t k);

// ---- tls.cpp: thread-local data. Code asks for its address: the data of a context is one block, which each thread gets when it first asks.

constexpr size_t NoTls = static_cast<size_t>(-1);
struct Tls {
  size_t id = NoTls, size = 0, align = 1;
  std::string image;       // the first bytes; the others are 0
};
struct TlsVar {
  Tls *tls;
  size_t off;
};
void *tls_get(const TlsVar *v);
void tls_free(const Tls &t);   // the calling thread's block
size_t tls_id();

// ---- frames.cpp

struct Frames {
  unsigned char *list = nullptr;   // SIZE bytes and a zero word
  size_t size = 0;
  unsigned char *code = nullptr;   // what they are of, LENGTH bytes
  size_t length = 0;
};
void frames_add(const Frames &f);
void frames_remove(const Frames &f);

// ---- load.cpp

struct Target {            // what a symbol of an object stands for
  uint64_t addr = 0;
  int32_t stub = -1;
  bool tls = false;
};
struct Region;             // reloc.cpp
struct Image;
struct Profile;

// An exported name of a context, whose units are loaded one after another (pathb_jit_update): each is an Image.
struct Name {
  uint64_t addr = 0;       // of a function with a slot: its stub's, which is the function's address for all code. tls: the place in owner's block
  uint64_t *slot = nullptr;   // where the stub reads the address of the function's current code
  Image *owner = nullptr;  // whose memory addr and slot are in
  Image *body = nullptr;   // whose code the slot has
  bool tls = false;
  // The function as its IL last said it: a unit of the link or of pathb_jit_update, and its code there. pathb_jit_tier compiles that again,
  // and the slot gets that code back when a function that was inlined into the tier's gets new code.
  Image *source = nullptr;
  uint32_t unit = 0;
  uint64_t code = 0;
};
using Names = std::unordered_map<std::string, Name>;
// The name in Names of a function with a slot that a unit does not export: no symbol is like that.
std::string local_name(const Image &im, uint32_t unit, std::string_view name);
inline bool is_local(const std::string &name) { return name[0] == '\1'; }

// Memory that the code of several images is in (pathb_jit_auto). It goes with the last of them.
struct Chunk {
  unsigned char *mem;
  size_t len, used = 0;
  Chunk(unsigned char *m, size_t n) : mem(m), len(n) {}
  Chunk(const Chunk &) = delete;
  ~Chunk();
};

struct Image {
  std::shared_ptr<Chunk> *arena = nullptr;   // of the context: where its code may go when it has no data, and the chunk that it went to
  std::shared_ptr<Chunk> chunk;
  unsigned char *mem = nullptr;
  size_t len = 0;
  std::unordered_map<std::string, uint64_t> globals;
  std::vector<std::unordered_map<std::string, uint64_t>> locals;   // by unit
  std::unordered_map<std::string, size_t> tlsvars;                 // name: the place in the block
  std::vector<std::unique_ptr<TlsVar>> vars;
  Tls tls;
  struct Entry {
    bool fini;
    int prio;
    void *fn;
  };
  std::vector<Entry> startup;
  Frames frames;                         // registered with the unwinder, if there is a list
  std::vector<void *> debug;             // entries of GDB's JIT interface
  std::string keep;                      // an import that registers a handler which cannot run early
  void *dso = nullptr;                   // the code's __dso_handle
  // A unit that came after the link:
  struct Export {
    std::string name;
    uint64_t addr;
    uint64_t *slot;
    bool tls;
    uint64_t code;                       // with a slot: where the function is
    uint32_t unit;
    bool local;                          // of the unit alone (Config::all): NAME is local_name's
  };
  std::vector<Unit> sources;             // its units' IL, kept when the profile is on (pathb_jit_tier reads it)
  std::vector<std::unique_ptr<Source>> read;   // and what was read of each, made when it is needed first
  const Image *origin = nullptr;         // of pathb_jit_tier: the image and the unit of the function, whose own names its code may use
  uint32_t origin_unit = 0;
  std::vector<std::string> inlined;      // of pathb_jit_tier: the exported functions that are inlined in its code
  std::vector<Export> exports;           // the exported names that it is the first to define
  std::vector<std::pair<std::string, uint64_t>> replaces;   // its code for functions of earlier units that have a slot
  std::vector<Image *> uses;             // the earlier units whose names its code has the addresses of
  size_t bodies = 0;                     // the slots whose code is here
  bool begun = false;                    // its constructors ran
  char handle = 0;                       // its address is dso
  Profile *profile = nullptr;            // the context's, for code that counts
  struct Counts {
    uint64_t record;
    std::string name;
    uint32_t unit;
  };
  std::vector<Counts> records;           // the functions that count: the record's address, the name and the unit
  uint32_t serial = 0;                   // the context's number of it
  bool cont = false;                     // of pathb_jit_osr: a continuation of a function of origin
  Image() = default;
  Image(const Image &) = delete;
  Image &operator=(const Image &) = delete;
  ~Image();
};
// BEFORE: the names of the context's earlier units. SLOTS: each exported function gets a stub and a slot.
void load(Image &im, const std::vector<Object> &objs, size_t units, const Marks &m, bool gdb, const Names *before, bool slots);

// ---- the profile (jit.cpp)

struct Profile {           // of a context
  long long (*hot)(void *user, const char *function, const void *sites, size_t n) = nullptr;   // PathbJitHot
  void *user = nullptr;
  pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  struct Counted {
    std::string name;
    Image *image;
    uint32_t unit;
  };
  std::unordered_map<uint64_t, Counted> functions;   // by the address of the function's record
  void *(*osr)(void *context, void *record, long long block) = nullptr;   // pathb_jit_osr: the continuation's code, or null
  long long (*automatic)(void *context, void *record) = nullptr;   // pathb_jit_auto: in the place of hot
  void *context = nullptr;
};
constexpr char ProfPrefix[] = "__pathb_jit_prof.";
extern "C" void pathb_jit_hot_(void *record);   // what the code calls when a count runs out (__pathb_jit_hot)
extern "C" void *pathb_jit_osr_(void *record, long long block);   // and when it runs out at the start of a loop's round (__pathb_jit_osr)

// ---- gdb.cpp

bool gdb_wanted();
void *gdb_add(std::string elf);
void gdb_remove(void *);

// ---- cache.cpp

std::string cache_key(const std::vector<Unit> &units, const std::string &config);   // the file's name; CONFIG: Config::key
std::string cache_key(const std::string &digest, const std::string &config);   // of a function of the unit with that digest; CONFIG: Tier::key
std::string cache_digest(const std::string &text);
bool cache_load(const std::string &dir, const std::string &key, std::vector<Object> &objs, size_t *functions);
void cache_save(const std::string &dir, const std::string &key, const std::vector<Object> &objs, size_t functions, bool trim = true);
// One function that was compiled again (pathb_jit_tier, pathb_jit_osr): its object, and what the Tier says was done.
bool cache_load(const std::string &dir, const std::string &key, Object &o, Tier &t);
void cache_save(const std::string &dir, const std::string &key, const Object &o, const Tier &t);
int cache_trim(const char *dir, unsigned long long max, const char *keep);

// ---- the machine's relocations (reloc.cpp)

extern const unsigned machine;
struct Region {
  unsigned char *mem;
  size_t got, stubs;                    // where they start
  int32_t ngot = 0, nstub = 0;
  std::unordered_map<uint64_t, int32_t> slots;   // by the address that is in it
  unsigned char *gotslot(uint64_t addr);
  unsigned char *stub(Target &t);
};
extern const size_t stubsize, slotstubsize;
void slotstub(unsigned char *stub, const unsigned char *slot);   // the code that jumps to the address in SLOT, which may change at any time
bool wants_got(unsigned type);          // whether the relocation needs a slot even when the symbol is defined in its object
bool wants_near(unsigned type);         // whether the symbol has to be within 2 GB, or so, of the code
bool wants_low(unsigned type);          // whether the symbol's address has to be a 32-bit number
size_t relsize(unsigned type);          // the bytes that it writes
// Applies the N relocations of the section at BASE; T: the targets of its object's symbols. Throws Failed; NAME gives a symbol's name.
struct Relocs {
  unsigned char *base;
  size_t size;
  const Elf64_Rela *rel;
  size_t n;
  Target *const *t;
  size_t nt;
};
void relocate(Region &g, const Relocs &r, const std::string &where);

}  // namespace pjit
