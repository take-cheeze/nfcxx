/* What qbemir does differently by operating system: Linux, and macOS on Apple silicon (docs/notes/qbe-mir.md, "Targets",
   "macOS"). */
#ifndef QBEMIR_OS_H
#define QBEMIR_OS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __APPLE__

#include <pthread.h>
#include <unwind.h>

/* an assembly name, and what makes it visible to this library only */
#define QOS_ASM(n) "_" n
#define QOS_HIDDEN(n) ".globl _" n "\n.private_extern _" n "\n"
#define QOS_FUNC(n) ""
#define QOS_SIZE(n) ""

typedef uintptr_t _Unwind_Ptr;   /* (<unwind.h> has no such name) */

/* Register the unwind tables at p (a list of CIEs and FDEs up to a zero word) of the code at code..code + len, and take
   them back, before the code is freed (qbemir-macho.c) */
void qos_addframes(void *p, const void *code, size_t len);
void qos_delframes(void *p, const void *code);

/* This thread may write code memory (on 1), or run it (on 0): memory mapped with MAP_JIT is never both */
static inline void qos_codewrite(int on) { pthread_jit_write_protect_np(!on); }

#define QOS_MTIM(st) ((st).st_mtimespec)

#else

#define QOS_ASM(n) n
#define QOS_HIDDEN(n) ".globl " n "\n.hidden " n "\n"
#define QOS_FUNC(n) ".type " n ", %function\n"
#define QOS_SIZE(n) ".size " n ", .-" n "\n"

extern void __register_frame(void *);
extern void __deregister_frame(void *);
/* unwind tables, a list of CIEs and FDEs up to a zero word, of the code at code..code + len */
static inline void qos_addframes(void *p, const void *code, size_t len) { (void)code; (void)len; __register_frame(p); }
static inline void qos_delframes(void *p, const void *code) { (void)code; __deregister_frame(p); }
static inline void qos_codewrite(int on) { (void)on; }

#define QOS_MTIM(st) ((st).st_mtim)

#endif
#endif
