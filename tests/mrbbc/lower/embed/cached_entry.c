#include <assert.h>

#include "mrbrt.h"

int mrbbc_cached_entry_Game_frame(MV *ret, MV *argv, MV *blk, void *epoch);
int mrbbc_entry_Game_change_frame(MV *ret, MV *argv, MV *blk, long argc);
void mrb_irep_0(MV *ret);

static int lookups;

int __real_mrbbc_find_any(const MV *recv, const char *name, long argc, long kw);
int __wrap_mrbbc_find_any(const MV *recv, const char *name, long argc, long kw) {
  lookups++;
  return __real_mrbbc_find_any(recv, name, argc, kw);
}

static void test_entry(MV *objects) {
  MV recv = MRBBC_NIL_INIT, ret = MRBBC_NIL_INIT, blk = MRBBC_NIL_INIT;
  long epoch = 0;
  mrb_irep_0(objects);
  mrbbc_ary_elt(&recv, objects, 0);
  const int before = lookups;
  assert(mrbbc_cached_entry_Game_frame(&ret, &recv, &blk, &epoch));
  assert(mrbbc_int_require(&ret) == 42);
  assert(lookups == before + 1);
  assert(mrbbc_cached_entry_Game_frame(&ret, &recv, &blk, &epoch));
  assert(mrbbc_int_require(&ret) == 42);
  assert(lookups == before + 1);

  assert(mrbbc_entry_Game_change_frame(&ret, &recv, &blk, 0));
  const int after_mutation = lookups;
  assert(!mrbbc_cached_entry_Game_frame(&ret, &recv, &blk, &epoch));
  assert(lookups == after_mutation + 1);
  const int id = mrbbc_find_any(&recv, "frame", 0, 0);
  mrbbc_user_call(id, &ret, &recv, &blk, 0);
  assert(mrbbc_int_require(&ret) == 99);
}

int main(void) {
  MV objects = MRBBC_NIL_INIT;
  mrbbc_run(test_entry, &objects);
}
