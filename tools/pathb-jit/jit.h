// The parts of pathb-jit (pathb-jit.h).
#pragma once
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined __APPLE__ && !defined PATHB_JIT_MACHO
#define PATHB_JIT_MACHO
#endif
#include "elf-types.h"

namespace pjit {

struct Failed : std::runtime_error {
  using std::runtime_error::runtime_error;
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
std::vector<Object> compile(const std::vector<Unit> &units, const Marks &m, int threads, size_t *functions);

// ---- tls.cpp: thread-local data. Code asks for its address: the data of a context is one block, which each thread gets when it first asks.

struct Tls {
  size_t id = 0, size = 0, align = 1;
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

struct Image {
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
  void *dso = nullptr;                   // the context's __dso_handle
  Image() = default;
  Image(const Image &) = delete;
  Image &operator=(const Image &) = delete;
  ~Image();
};
void load(Image &im, const std::vector<Object> &objs, size_t units, const Marks &m, bool gdb);

// ---- gdb.cpp

bool gdb_wanted();
void *gdb_add(std::string elf);
void gdb_remove(void *);

// ---- cache.cpp

std::string cache_key(const std::vector<Unit> &units);                          // the file's name
bool cache_load(const std::string &dir, const std::string &key, std::vector<Object> &objs, size_t *functions);
void cache_save(const std::string &dir, const std::string &key, const std::vector<Object> &objs, size_t functions);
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
extern const size_t stubsize;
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
