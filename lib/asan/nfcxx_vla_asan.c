/*
nfcxx_vla_asan.c -- the runtime of C++ variable-length arrays under -fsanitize=address (docs/notes/asan.md, "C++
variable-length arrays"). EDG lowers a VLA to these four calls; EDG's own implementation is 3rd/edg/lib_src/vla_alloc.c,
in libC.a.

The driver links this object ahead of libC.a (scripts/asan-vla.rb), so the symbols here are the ones EDG's generated code
calls, and vla_alloc.o of libC.a is not pulled in. EDG's allocator serves a VLA under 4096 bytes from one shared 32700-byte
block: no redzone separates two such VLAs, so an overflow of one writes into the next, unreported, and the pool is not
thread-safe. This one gives every VLA a malloc block of exactly the requested size. libasan intercepts malloc, so each VLA
gets redzones, and the block is freed when the VLA's scope ends: a pointer kept past the scope is a heap-use-after-free.

The bookkeeping is EDG's: a stack of records (block, frame marker) per thread. __vla_dealloc pops to the record of its
slot, freeing the records above it (those belong to scopes a jump left). A longjmp (EDG's exception runtime) can leave
records of frames that are no longer on the stack; __vla_alloc finds them by their frame markers and frees them.

Built by scripts/asan-vla.rb with -fsanitize=address. The functions that take the address of a local (the frame markers
point into the stack) are built with no_sanitize_address, so that the markers are real stack addresses even when
libasan's use-after-return detection is on.
*/

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct vla_record {
  void *storage;        /* the block a VLA's slot points to */
  uintptr_t frame_marker;   /* an address in the frame of the __vla_alloc call that made the record (an integer: the
                               record outlives the frame, and only its order matters) */
  size_t size;              /* what __vla_alloc was asked for */
  void *moved;              /* where the program has the array instead (__vla_move) */
} vla_record;

static __thread vla_record *records;
static __thread ptrdiff_t last = -1;   /* the newest record, -1 when there is none */
static __thread ptrdiff_t capacity;

/* the end of a thread: its records (and the blocks of arrays that a longjmp left) */
#include <pthread.h>
static pthread_key_t key;
static int have_key;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static void end_of_thread(void *unused) {
  (void)unused;
  for (; last >= 0; last--) free(records[last].storage);
  free(records);
  records = NULL;
  capacity = 0;
}
static void make_key(void) { have_key = pthread_key_create(&key, end_of_thread) == 0; }

static void fail(const char *msg) __attribute__((noreturn));
static void fail(const char *msg) {
  fprintf(stderr, "nfcxx: %s\n", msg);
  abort();
}

/* The direction the stack grows in, measured against a local of the caller (caller_local is an address in __vla_alloc's
   real frame). Not measured against the VLA's slot: under -fsanitize=address with detect_stack_use_after_return (the
   default of gcc 13's libasan) the slot of a function built with it can lie in libasan's fake stack, outside the real
   stack, where it says nothing about the direction. */
__attribute__((noinline, no_sanitize_address))
static int stack_grows_up(uintptr_t caller_local) {
  char here;
  return (uintptr_t)&here > caller_local;
}

/* A record is dead when its marker lies deeper in the stack than the __vla_alloc frame at here, the one of the current
   call: the frame that made the record was left by a longjmp. The stack grows towards higher addresses when grows_up. */
static int marker_is_dead(uintptr_t marker, uintptr_t here, int grows_up) {
  return grows_up ? marker > here : marker < here;
}

/* Free the records made by dead frames, newest first; stop at the first live one. */
static void free_dead(uintptr_t here, int grows_up) {
  ptrdiff_t i = last;
  while (i >= 0 && marker_is_dead(records[i].frame_marker, here, grows_up)) {
    free(records[i].storage);
    --i;
  }
  last = i;
}

/* ptr points to a pointer variable: allocate n_bytes and store the block's address in it. */
__attribute__((no_sanitize_address))
void __vla_alloc(void *ptr, ptrdiff_t n_bytes) {
  char here;   /* its address is the frame marker of the new record */
  int grows_up;
  void *storage;

  if (n_bytes == 0) {
    n_bytes = 1;   /* a zero-length VLA still has a block of its own */
  } else if (n_bytes < 0) {
    fail("negative VLA size");
  }
  grows_up = stack_grows_up((uintptr_t)&here);
  if (last >= 0) {
    free_dead((uintptr_t)&here, grows_up);
  }
  if (last + 1 == capacity) {
    ptrdiff_t n = capacity ? 2 * capacity : 64;
    vla_record *grown = realloc(records, (size_t)n * sizeof *grown);
    if (grown == NULL) {
      fail("VLA allocation failed");
    }
    records = grown;
    capacity = n;
    pthread_once(&once, make_key);
    if (have_key) pthread_setspecific(key, records);
  }
  storage = malloc((size_t)n_bytes);   /* exactly n_bytes: the redzone starts right after the VLA */
  if (storage == NULL) {
    fail("VLA allocation failed");
  }
  ++last;
  records[last].storage = storage;
  records[last].size = (size_t)n_bytes;
  records[last].moved = NULL;
  records[last].frame_marker = (uintptr_t)&here;
  *(void **)ptr = storage;
}

/* The size of the VLA of the pointer variable at ptr. */
size_t __vla_bytes(void *ptr) {
  ptrdiff_t i = last;
  while (i >= 0 && records[i].storage != *(void **)ptr) --i;
  if (i < 0) {
    fail("__vla_bytes: no VLA is allocated at this slot");
  }
  return records[i].size;
}

/* The VLA of the pointer variable at ptr is at `to` from now on: memory that the program gives back (OpenMP's `allocate`). */
void __vla_move(void *ptr, void *to) {
  void *slot = *(void **)ptr;
  ptrdiff_t i = last;
  while (i >= 0 && records[i].storage != slot) --i;
  if (i < 0) {
    fail("__vla_move: no VLA is allocated at this slot");
  }
  records[i].moved = to;
  *(void **)ptr = to;
}

/* ptr points to the pointer variable of a VLA: free its block, and the blocks of the scopes it left. */
void __vla_dealloc(void *ptr) {
  void *slot = *(void **)ptr;
  ptrdiff_t i = last;
  for (; i >= 0; --i) {
    void *storage = records[i].storage;
    int match = storage == slot || (records[i].moved != NULL && records[i].moved == slot);
    free(storage);
    if (match) {
      break;
    }
  }
  if (i < 0) {
    fail("__vla_dealloc: no VLA is allocated at this slot");
  }
  last = i - 1;
}

/* Like __vla_dealloc, but given the array's address rather than the address of the pointer variable. */
void __vla_dealloc_eh(void *ptr) {
  __vla_dealloc(&ptr);
}

/* The number of live VLA blocks of this thread (EDG's DEBUG runtime has the same function). */
long __vla_number_of_active_allocations(void) {
  return (long)last + 1;
}

/*
alloca under -fsanitize=address on Path B (docs/notes/asan.md, "Path B", milestone 4): the emitter allocates a block of
[32 | object | 32] bytes in the caller's frame (QBE's alloc16, with the size rounded up to 8) and calls
__nfcxx_asan_alloca_mark, which links the block into the frame's chain (the head is a slot of the function) and poisons the
redzones. The chain's record sits in the left redzone, so it costs no space: it is read and written here, never by
instrumented code. Before the function returns, __nfcxx_asan_alloca_release unpoisons every block of the chain, so the stack the
next call reuses has no stale redzone. A longjmp or throw out of the function skips the release; libasan's longjmp interceptor
clears the dead frame.
*/
#include <sanitizer/asan_interface.h>

typedef struct alloca_record {
  struct alloca_record *prev;
  size_t total;   /* the size of the whole block: both redzones and the object */
} alloca_record;

__attribute__((no_sanitize_address)) void __nfcxx_asan_alloca_mark(void *block, size_t size, void **head) {
  alloca_record *r = (alloca_record *)block;
  r->prev = (alloca_record *)*head;
  r->total = size + 64;
  *head = r;
  ASAN_POISON_MEMORY_REGION(block, 32);
  ASAN_POISON_MEMORY_REGION((char *)block + 32 + size, 32);
}

__attribute__((no_sanitize_address)) void __nfcxx_asan_alloca_release(void *head) {
  for (alloca_record *r = (alloca_record *)head; r != NULL;) {
    alloca_record *prev = r->prev;
    ASAN_UNPOISON_MEMORY_REGION(r, r->total);
    r = prev;
  }
}
