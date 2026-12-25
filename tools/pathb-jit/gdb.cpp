// GDB's JIT interface (the GDB manual, "JIT Compilation Interface"): a debugger stops in __jit_debug_register_code and reads the object that
// the descriptor then names. The objects are the ones that were loaded, with the addresses of their sections (load.cpp): the names, the
// lines and the unwind tables are those of the assembler. Nothing of it is done when no debugger is there.
#include <pthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "jit.h"

// The names and the layout are the interface. Weak: another JIT in the process (LLVM's) shares them. Exported: GDB takes no local symbols.
#pragma GCC visibility push(default)
extern "C" {
struct jit_code_entry {
  jit_code_entry *next_entry, *prev_entry;
  const char *symfile_addr;
  uint64_t symfile_size;
};
struct jit_descriptor {
  uint32_t version;
  uint32_t action_flag;   // 0 nothing, 1 register, 2 unregister
  jit_code_entry *relevant_entry, *first_entry;
};
__attribute__((weak)) jit_descriptor __jit_debug_descriptor = {1, 0, nullptr, nullptr};
__attribute__((weak, noinline, used)) void __jit_debug_register_code(void) { __asm__ volatile("" ::: "memory"); }
}
#pragma GCC visibility pop

namespace pjit {

namespace {

struct Entry : jit_code_entry {
  std::string elf;
};
pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

void tell(Entry *e, uint32_t what) {
  __jit_debug_descriptor.relevant_entry = e;
  __jit_debug_descriptor.action_flag = what;
  __jit_debug_register_code();
  __jit_debug_descriptor.action_flag = 0;
}

}  // namespace

// A debugger that comes later finds what is registered by then: PATHB_JIT_GDB=1 is for that.
bool gdb_wanted() {
#if defined PATHB_JIT_MACHO   // (LLDB does not read them)
  return false;
#else
  if (const char *e = getenv("PATHB_JIT_GDB"); e && *e) return *e != '0';
  bool traced = false;
  if (FILE *f = fopen("/proc/self/status", "r")) {
    char line[256];
    while (fgets(line, sizeof line, f))
      if (!strncmp(line, "TracerPid:", 10)) {
        traced = atoi(line + 10) != 0;
        break;
      }
    fclose(f);
  }
  return traced;
#endif
}

void *gdb_add(std::string elf) {
  Entry *e = new Entry;
  e->elf = std::move(elf);
  e->symfile_addr = e->elf.data();
  e->symfile_size = e->elf.size();
  e->prev_entry = nullptr;
  pthread_mutex_lock(&mutex);
  e->next_entry = __jit_debug_descriptor.first_entry;
  if (e->next_entry) e->next_entry->prev_entry = e;
  __jit_debug_descriptor.first_entry = e;
  tell(e, 1);
  pthread_mutex_unlock(&mutex);
  return e;
}

void gdb_remove(void *p) {
  Entry *e = (Entry *)p;
  pthread_mutex_lock(&mutex);
  (e->prev_entry ? e->prev_entry->next_entry : __jit_debug_descriptor.first_entry) = e->next_entry;
  if (e->next_entry) e->next_entry->prev_entry = e->prev_entry;
  tell(e, 2);
  pthread_mutex_unlock(&mutex);
  delete e;
}

}  // namespace pjit
