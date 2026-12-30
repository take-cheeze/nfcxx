/* A malloc for tests/mrbbc/lower/run.sh's alloc_order check (LD_PRELOAD, Linux): it hands out addresses in the opposite
 * order to the C library's. Blocks are cut downwards from one large mapping, so a block allocated later is at a lower
 * address; a freed block is kept on the list of its size and taken again first. A lowerer whose output depends on the
 * order of two heap addresses (a container keyed by pointers that is iterated, say) writes a different IR under it.
 * With ALLOC_REVERSE_SAY set, the process says on stderr at its end that this malloc was in use. */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define ARENA ((size_t)1 << 36) /* address space only: pages are taken as they are written */
typedef struct Hdr {
  size_t size; /* the block's size: its list's, or with bit 3 set a block of no list (memalign's) */
  struct Hdr *next;
} Hdr; /* the 16 bytes before a block */
static char *low, *top;
static Hdr *lists[192];

static void arena(void) {
  low = mmap(0, ARENA, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (low == MAP_FAILED) abort();
  top = low + ARENA;
}
/* the list of a size, which is rounded up to the list's size: multiples of 16 up to 2048, then powers of two */
static int list_of(size_t *size) {
  size_t n = (*size + 15) & ~(size_t)15, c = 4096;
  int b = 129;
  if (n == 0) n = 16;
  if (n <= 2048) {
    *size = n;
    return (int)(n / 16);
  }
  while (c < n) {
    c <<= 1;
    ++b;
  }
  *size = c;
  return b;
}
static void *cut(size_t n, size_t align) {
  uintptr_t p;
  if (top == NULL) arena();
  p = ((uintptr_t)top - n) & ~(uintptr_t)(align - 1);
  if (p < (uintptr_t)low + 16 || n > ARENA / 2) abort();
  top = (char *)p - 16;
  return (void *)p;
}
void *malloc(size_t size) {
  size_t n = size;
  int b = list_of(&n);
  Hdr *h = lists[b];
  char *p;
  if (h != NULL) {
    lists[b] = h->next;
    return (char *)h + 16;
  }
  p = cut(n, 16);
  ((Hdr *)(p - 16))->size = n;
  return p;
}
void free(void *q) {
  Hdr *h;
  size_t n;
  int b;
  if (q == NULL) return;
  h = (Hdr *)((char *)q - 16);
  n = h->size;
  if ((n & 8) != 0) return; /* (not reused) */
  b = list_of(&n);
  h->next = lists[b];
  lists[b] = h;
}
void *calloc(size_t count, size_t size) {
  size_t n = count * size;
  void *p;
  if (size != 0 && n / size != count) return NULL;
  p = malloc(n);
  memset(p, 0, n);
  return p;
}
void *realloc(void *q, size_t size) {
  size_t have;
  void *p;
  if (q == NULL) return malloc(size);
  have = ((Hdr *)((char *)q - 16))->size & ~(size_t)15;
  if (size <= have) return q;
  p = malloc(size);
  memcpy(p, q, have);
  free(q);
  return p;
}
void *memalign(size_t align, size_t size) {
  size_t n = (size + 15) & ~(size_t)15;
  char *p;
  if (align <= 16) return malloc(size);
  if (n == 0) n = 16;
  p = cut(n, align);
  ((Hdr *)(p - 16))->size = n | 8;
  return p;
}
void *aligned_alloc(size_t align, size_t size) { return memalign(align, size); }
int posix_memalign(void **out, size_t align, size_t size) {
  *out = memalign(align, size);
  return 0;
}
void *valloc(size_t size) { return memalign(4096, size); }
void *pvalloc(size_t size) { return memalign(4096, (size + 4095) & ~(size_t)4095); }
size_t malloc_usable_size(void *q) { return q == NULL ? 0 : ((Hdr *)((char *)q - 16))->size & ~(size_t)15; }

__attribute__((destructor)) static void say(void) {
  static const char text[] = "alloc_reverse: in use\n";
  if (getenv("ALLOC_REVERSE_SAY") != NULL) (void)!write(2, text, sizeof text - 1);
}
