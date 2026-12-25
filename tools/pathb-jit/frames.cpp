// The code's unwind tables (one list of CIEs and FDEs up to a zero word, for each context) and the process's unwinder.
#include "jit.h"

#if !defined __APPLE__
extern "C" {
void __register_frame(void *);
void __deregister_frame(void *);
}

namespace pjit {
void frames_add(const Frames &f) { __register_frame(f.list); }
void frames_remove(const Frames &f) { __deregister_frame(f.list); }
}  // namespace pjit

#else
// Apple's __register_frame takes one FDE, and such a frame has no Mach-O header: macOS 15's unw_set_reg, which a personality calls to set a
// landing pad, reads the header of the frame's image without a test for none, and crashes. So the other way (macOS 14 and later): the unwinder
// asks a function of ours for the tables of an address, and gets a header with them. It keeps the FDEs that it finds by that header, so each
// registration has its own, to take them back by. Without that interface it is __register_frame.
#include <pthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

extern "C" {
struct unw_dynamic_unwind_sections {   // (libunwind's own header, which the SDK does not have)
  uintptr_t dso_base, dwarf_section;
  size_t dwarf_section_length;
  uintptr_t compact_unwind_section;
  size_t compact_unwind_section_length;
};
typedef int FindSections(uintptr_t, unw_dynamic_unwind_sections *);
int __unw_add_find_dynamic_unwind_sections(FindSections *) __attribute__((weak_import));
int __unw_remove_find_dynamic_unwind_sections(FindSections *) __attribute__((weak_import));
void __unw_remove_dynamic_fde(uintptr_t) __attribute__((weak_import));
void __register_frame(const void *);
void __deregister_frame(const void *);
}

namespace pjit {

namespace {

struct Entry {
  uint32_t header[8];   // mach_header_64: arm64, a dynamic library, without commands
  Frames f;
};
// The unwinder calls find with a lock of its own held, which adding and removing find takes too: that is done with FINDING held, never TABLE.
pthread_rwlock_t table = PTHREAD_RWLOCK_INITIALIZER;
pthread_mutex_t finding = PTHREAD_MUTEX_INITIALIZER;
size_t contexts;
std::map<uintptr_t, Entry *> &entries() {   // by the end of the code; never destroyed: code may throw while the process ends
  static auto *m = new std::map<uintptr_t, Entry *>;
  return *m;
}

int find(uintptr_t pc, unw_dynamic_unwind_sections *r) {
  pthread_rwlock_rdlock(&table);
  auto i = entries().upper_bound(pc);
  const bool ok = i != entries().end() && (uintptr_t)i->second->f.code <= pc;
  if (ok) *r = {(uintptr_t)i->second->header, (uintptr_t)i->second->f.list, i->second->f.size, 0, 0};
  pthread_rwlock_unlock(&table);
  return ok;
}

bool asks() { return __unw_add_find_dynamic_unwind_sections && __unw_remove_find_dynamic_unwind_sections && __unw_remove_dynamic_fde; }

void each(const unsigned char *p, void (*fn)(const void *)) {
  for (uint32_t w[2]; memcpy(w, p, 4), w[0]; p += 4 + w[0]) {
    memcpy(w, p, 8);
    if (w[1]) fn(p);   // (0: a CIE)
  }
}

}  // namespace

void frames_add(const Frames &f) {
  if (!asks()) return each(f.list, __register_frame);
  auto *e = new Entry{{0xfeedfacf, 0x0100000c, 0, 6, 0, 0, 0, 0}, f};
  pthread_mutex_lock(&finding);
  if (!contexts++ && __unw_add_find_dynamic_unwind_sections(find)) {
    fputs("pathb-jit: the unwinder takes no more tables\n", stderr);
    abort();
  }
  pthread_mutex_unlock(&finding);
  pthread_rwlock_wrlock(&table);
  entries()[(uintptr_t)f.code + f.length] = e;
  pthread_rwlock_unlock(&table);
}

void frames_remove(const Frames &f) {
  if (!asks()) return each(f.list, __deregister_frame);
  pthread_rwlock_wrlock(&table);
  auto i = entries().find((uintptr_t)f.code + f.length);
  Entry *e = i->second;
  entries().erase(i);
  pthread_rwlock_unlock(&table);
  __unw_remove_dynamic_fde((uintptr_t)e->header);
  delete e;
  pthread_mutex_lock(&finding);
  if (!--contexts) __unw_remove_find_dynamic_unwind_sections(find);   // (this library may be unloaded)
  pthread_mutex_unlock(&finding);
}

}  // namespace pjit
#endif
