// Volatile loads are made exactly once each, in order, used or not: the function reads a page that faults, and the SIGSEGV handler notes each
// address read. On x86-64 it opens the page for the one instruction (the trap flag) and closes it again, so every load is seen; elsewhere the
// page stays open after the first one, which is the load whose value is not used.
#include <csignal>
#include <cstring>
#include <sys/mman.h>
#ifdef __x86_64__
#include <ucontext.h>
#endif
#include <unistd.h>
#include "host.h"

static const char il[] =
    "export function l $f(l %p) {\n@start\n"
    "	%u =w vloadub %p\n"                 // not used
    "	%q =l add %p, 8\n"
    "	%a =w vloadsw %q\n	%b =w vloadsw %q\n"   // the same twice
    "	jnz 1, @one, @two\n@one\n"
    "	%c =w vloadsw %q\n"                 // and again in the next block
    "	%r =l add %p, 16\n	%d =l vload %r\n"  // not used
    "	%s =l add %p, 24\n	%e =d vload %s\n	%g =l dtosi %e\n"
    "	jmp @two\n@two\n"
    "	%v =w phi @start 0, @one %c\n"
    "	%x =w add %a, %b\n	%x =w add %x, %v\n	%y =l extsw %x\n	%y =l add %y, %p\n"
    "	%t =l add %p, 32\n	%w =w vloadsh %t\n"   // not used
    "	ret %y\n}\n";

static char *page;
static volatile int at[64], n;

static void segv(int, siginfo_t *i, void *u) {
  char *a = (char *)i->si_addr;
  if (a < page || a >= page + 4096 || n == 64) _exit(9);
  at[n] = (int)(a - page), n = n + 1;
  mprotect(page, 4096, PROT_READ | PROT_WRITE);
#ifdef __x86_64__
  ((ucontext_t *)u)->uc_mcontext.gregs[REG_EFL] |= 0x100;
#endif
  (void)u;
}
static void trap(int, siginfo_t *, void *u) {
  mprotect(page, 4096, PROT_NONE);
#ifdef __x86_64__
  ((ucontext_t *)u)->uc_mcontext.gregs[REG_EFL] &= ~0x100;
#endif
  (void)u;
}

int main() {
  long (*f)(char *) = sym<long(char *)>(jit_of(il), "f");
  page = (char *)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  int five = 5;
  double one = 1;
  memcpy(page + 8, &five, 4), memcpy(page + 24, &one, 8);
  mprotect(page, 4096, PROT_NONE);
  struct sigaction s = {};
  s.sa_flags = SA_SIGINFO;
  s.sa_sigaction = segv, sigaction(SIGSEGV, &s, nullptr);
  sigaction(SIGBUS, &s, nullptr);   // (macOS says so for a page without access)
  s.sa_sigaction = trap, sigaction(SIGTRAP, &s, nullptr);
  long r = f(page) - (long)page;
  std::string got, want = "0 8 8 8 16 24 32 ";
#ifndef __x86_64__
  want = "0 ";
#endif
  for (int i = 0; i < n; i++) got += std::to_string(at[i]) + " ";
  Checks check;
  check(got == want, ("volatile loads at " + got).c_str());
  check(r == 15, "their values");
  return check.failed;
}
