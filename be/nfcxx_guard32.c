/* Function-local statics of --target=rv32* with the A extension, where several harts may run a function for the first time at
   once: libstdc++'s guards on bare metal assume one thread. Compiled into the archive of scripts/nfcxx-rv32.rb, ahead of
   libstdc++. Without the A extension this file is empty, unless
   NFCXX_RV32_GUARDS is defined: for harts that have a lock of their own (__nfcxx_atomic_lock). A guard is 64 bits (Itanium C++ ABI): byte 0 says that the object is
   made, byte 1 that a hart is making it. A hart that makes one again while doing so waits for ever. */
#if defined(__riscv_atomic) || defined(NFCXX_RV32_GUARDS)
extern unsigned __nfcxx_atomic_lock(void);
extern void __nfcxx_atomic_unlock(unsigned);

typedef unsigned long long guard_t;

#define FENCE() __asm__ volatile("fence rw, rw" : : : "memory")

int __cxa_guard_acquire(guard_t *g)
{
  volatile unsigned char *b = (volatile unsigned char *)g;
  for (;;) {
    FENCE();
    unsigned s = __nfcxx_atomic_lock();
    const int made = b[0], busy = b[1];
    if (!made && !busy) b[1] = 1;
    __nfcxx_atomic_unlock(s);
    FENCE();
    if (made) return 0;
    if (!busy) return 1;
  }
}

static void leave(guard_t *g, int made)
{
  volatile unsigned char *b = (volatile unsigned char *)g;
  FENCE(); /* the object, before the flag */
  unsigned s = __nfcxx_atomic_lock();
  b[0] = made;
  b[1] = 0;
  __nfcxx_atomic_unlock(s);
  FENCE();
}

void __cxa_guard_release(guard_t *g) { leave(g, 1); }
void __cxa_guard_abort(guard_t *g) { leave(g, 0); }
#else
typedef int nfcxx_no_guards; /* ISO C wants a declaration */
#endif
