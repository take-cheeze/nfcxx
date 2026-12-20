/* __vla_alloc and __vla_dealloc, which the front end calls for a variable length array: a block from the heap, its address
   stored at slot (a local of the array's frame). The stack grows down, so a block whose slot lies below a new one's belongs
   to a frame a longjmp has left, and is freed then. */
#include <stddef.h>
#include <stdlib.h>

typedef struct Vla {
  struct Vla *next;
  void **slot;
  _Alignas(8) unsigned char data[];
} Vla;

static _Thread_local Vla *vlas;

static void drop(void **slot) {
  while (vlas != NULL && vlas->slot <= slot) {
    Vla *v = vlas;
    vlas = v->next;
    free(v);
  }
}

void __vla_alloc(void **slot, size_t size) {
  Vla *v;
  drop(slot);
  v = malloc(sizeof *v + size);
  if (v == NULL) abort();
  v->slot = slot;
  v->next = vlas;
  vlas = v;
  *slot = v->data;
}

void __vla_dealloc(void **slot) { drop(slot); }
