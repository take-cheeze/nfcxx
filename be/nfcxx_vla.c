/* nfcxx_vla.c -- variable-length arrays of Path B programs. EDG lowers one to a pointer, __vla_alloc(&POINTER, SIZE) at its
   declaration and __vla_dealloc(&POINTER) (or __vla_dealloc_eh(POINTER), for an exception) where its scope ends.

   EDG's own allocator (3rd/edg/lib_src/vla_alloc.c) has one pool for the whole program, without a lock: two threads with such
   arrays destroyed each other's. This one has a pool for each thread, which is freed when the thread ends. It is a part of
   libnfcxxld.a (scripts/pathb-ldrt.rb), ahead of libC.a, so EDG's is not linked. (-fsanitize=address has its own:
   lib/asan/nfcxx_vla_asan.c.)

   A pool is a stack: the arrays of a thread end in the opposite order of their beginning. The storage comes from blocks of
   BLOCK bytes; a larger array has a block of its own. A longjmp leaves arrays without a __vla_dealloc: they go when an array
   outside of them ends, or when __vla_alloc is called from a frame above theirs. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* weak: the ones of an ASan link, an object that comes after the archive on its line, win */
#if defined(_WIN32) || defined(__APPLE__)
#define WEAK
#else
#define WEAK __attribute__((weak))
#endif

#define BLOCK 32600
#define ALIGN 16

typedef struct block {
  struct block *prev;
  size_t size, used;
} block;

/* in front of each array */
typedef struct record {
  struct record *prev;
  uintptr_t frame;      /* of the __vla_alloc call: tells whether the function that called it can still run */
  block *in;
  size_t before;        /* what was used of the block */
  size_t size;          /* what __vla_alloc was asked for */
  void *moved;          /* where the program has the array instead (__vla_move) */
} record;

#define HEAD(t) ((sizeof(t) + ALIGN - 1) / ALIGN * ALIGN)

static __thread record *top;
static __thread block *blocks, *spare;
static __thread long live;

static void fail(const char *why) {
  fprintf(stderr, "%s\n", why);
  abort();
}

#if !defined(_WIN32)
/* The end of a thread. The functions are weak: a program without them has no threads. */
#include <pthread.h>
#if !defined(__APPLE__)
#pragma weak pthread_key_create
#pragma weak pthread_setspecific
#pragma weak pthread_once
#endif
static pthread_key_t key;
static int have_key;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static __thread int noted;

static void end_of_thread(void *unused) {
  (void)unused;
  while (blocks != NULL) {
    block *b = blocks;
    blocks = b->prev;
    free(b);
  }
  free(spare);
  spare = NULL;
  top = NULL;
  live = 0;
  noted = 0;
}
static void make_key(void) { have_key = pthread_key_create(&key, end_of_thread) == 0; }
static void note_thread(void) {
  if (noted || pthread_key_create == NULL || pthread_setspecific == NULL || pthread_once == NULL) return;
  noted = 1;
  pthread_once(&once, make_key);
  if (have_key) pthread_setspecific(key, &noted);
}
#else
static void note_thread(void) {}
#endif

static void pop(void) {
  record *r = top;
  block *b = r->in;
  top = r->prev;
  live--;
  b->used = r->before;
  if (b->used != 0) return;
  blocks = b->prev;             /* an array in a loop does not call malloc each time */
  if (spare == NULL && b->size == BLOCK) spare = b;
  else free(b);
}

WEAK __attribute__((noinline)) void __vla_alloc(void *slot, ptrdiff_t size) {
  uintptr_t frame = (uintptr_t)__builtin_frame_address(0);
  size_t n;
  record *r;
  if (size < 0) fail("Variable-length array has a negative size");
  while (top != NULL && top->frame < frame) pop();
  n = HEAD(record) + (size == 0 ? ALIGN : ((size_t)size + ALIGN - 1) / ALIGN * ALIGN);
  if (blocks == NULL || blocks->size - blocks->used < n) {
    block *b;
    note_thread();
    if (n <= BLOCK && spare != NULL) {
      b = spare;
      spare = NULL;
    } else {
      size_t s = n > BLOCK ? n : BLOCK;
      b = (block *)malloc(HEAD(block) + s);
      if (b == NULL) fail("Variable-length array allocation failed");
      b->size = s;
    }
    b->used = 0;
    b->prev = blocks;
    blocks = b;
  }
  r = (record *)(void *)((char *)blocks + HEAD(block) + blocks->used);
  r->prev = top;
  r->frame = frame;
  r->in = blocks;
  r->before = blocks->used;
  r->size = (size_t)size;
  r->moved = NULL;
  blocks->used += n;
  top = r;
  live++;
  *(void **)slot = (char *)r + HEAD(record);
}

static void end_array(void *array) {
  for (;;) {
    int last;
    if (top == NULL) fail("Variable-length array: the end of one that is not known");
    last = (top->moved != NULL && top->moved == array) || (char *)top + HEAD(record) == (char *)array;
    pop();
    if (last) return;
  }
}
/* The size of the array of slot. */
WEAK size_t __vla_bytes(void *slot) {
  record *r;
  for (r = top; r != NULL && (char *)r + HEAD(record) != *(char **)slot; r = r->prev) {}
  if (r == NULL) fail("Variable-length array: the size of one that is not known");
  return r->size;
}
/* The array of slot is at `to` from now on: memory that the program gives back (OpenMP's `allocate`). */
WEAK void __vla_move(void *slot, void *to) {
  record *r;
  for (r = top; r != NULL && (char *)r + HEAD(record) != *(char **)slot; r = r->prev) {}
  if (r == NULL) fail("Variable-length array: the move of one that is not known");
  r->moved = to;
  *(void **)slot = to;
}
WEAK void __vla_dealloc(void *slot) { end_array(*(void **)slot); }
WEAK void __vla_dealloc_eh(void *array) { end_array(array); }

/* EDG's, for tests: how many arrays this thread has */
WEAK long __vla_number_of_active_allocations(void) { return live; }
