#include <assert.h>

#include "mrbrt.h"

void mrbbc_entry_Game_frame(MV *ret, MV *argv, MV *blk);
void mrbbc_entry_Game_change_frame(MV *ret, MV *argv, MV *blk);
void mrb_irep_0(MV *ret);

static int lookups;

int __real_mrbbc_find_any(const MV *recv, const char *name, long argc, long kw);
int __wrap_mrbbc_find_any(const MV *recv, const char *name, long argc, long kw) {
  lookups++;
  return __real_mrbbc_find_any(recv, name, argc, kw);
}

static void test_entry(MV *objects) {
  MV recv = MRBBC_NIL_INIT, ret = MRBBC_NIL_INIT, blk = MRBBC_NIL_INIT;
  mrb_irep_0(objects);
  mrbbc_ary_elt(&recv, objects, 0);
  const int before = lookups;
  mrbbc_entry_Game_frame(&ret, &recv, &blk);
  assert(mrbbc_int_require(&ret) == 42);

  mrbbc_entry_Game_change_frame(&ret, &recv, &blk);
  mrbbc_entry_Game_frame(&ret, &recv, &blk);
  assert(mrbbc_int_require(&ret) == 42);
  assert(lookups == before);

  const int id = mrbbc_find_any(&recv, "frame", 0, 0);
  mrbbc_user_call(id, &ret, &recv, &blk, 0);
  assert(mrbbc_int_require(&ret) == 99);
}

int main(void) {
  MV objects = MRBBC_NIL_INIT;
  mrbbc_run(test_entry, &objects);
}
