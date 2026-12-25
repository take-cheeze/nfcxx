// For PATHB_JIT_MACHO=1 (arch.sh): the variadic functions of the C library, called as on macOS, where all arguments after the named ones are on
// the stack in eight bytes each. That is what a va_list of AArch64 Linux reads when it says that no argument is in a register. The loader looks
// for pathb_apple_NAME first (tools/pathb-jit/load.cpp). A va_list there is the address of those arguments.
#include <stdarg.h>
#include <stdio.h>

typedef struct { void *stack, *gr, *vr; int gr_offs, vr_offs; } List;
#define LIST(sp) List l = {sp, 0, 0, 0, 0}; va_list ap; __builtin_memcpy(&ap, &l, sizeof l)
int apple_printf(const char *f, void *sp) { LIST(sp); return vprintf(f, ap); }
int apple_fprintf(FILE *o, const char *f, void *sp) { LIST(sp); return vfprintf(o, f, ap); }
int apple_sprintf(char *o, const char *f, void *sp) { LIST(sp); return vsprintf(o, f, ap); }
int apple_snprintf(char *o, size_t n, const char *f, void *sp) { LIST(sp); return vsnprintf(o, n, f, ap); }
int apple_sscanf(const char *s, const char *f, void *sp) { LIST(sp); return vsscanf(s, f, ap); }
#define ENTRY(name, reg) __asm__(".globl pathb_apple_" #name "\npathb_apple_" #name ":\n\tmov " #reg ", sp\n\tb apple_" #name "\n");
ENTRY(printf, x1) ENTRY(fprintf, x2) ENTRY(sprintf, x2) ENTRY(snprintf, x3) ENTRY(sscanf, x2)
#define SAME(name, as) __asm__(".globl pathb_apple_" #name "\npathb_apple_" #name ":\n\tb apple_" #as "\n");
SAME(vprintf, printf) SAME(vfprintf, fprintf) SAME(vsprintf, sprintf) SAME(vsnprintf, snprintf)

void pathb_apple_memset_pattern16(char *to, const char *of, size_t n) {   // (clang calls it)
  for (size_t k = 0; k < n; k++) to[k] = of[k % 16];
}
