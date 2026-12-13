/* mrbrt_gem_hash_ext.c: builtins of mruby-hash-ext (transform_values, transform_keys and invert), a part of the runtime
 * (mrbrt_internal.h). mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build
 * without the gem leaves out. The gem's other builtins share their dispatch with core methods and stay in mrbrt.c. */
#include "mrbrt_internal.h"

/* Hash#transform_values { |v| ... }: a new Hash with the same keys and the block's value for each. */
RT_SHARED void hash_transform_values(MV *dst, const MV *recv, const MV *blk) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 8);
  mv_store_counted(&roots[0], *recv);
  mv_store_counted(&roots[1], *blk);
  mrbbc_hash_new(&roots[2], 0);
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    mv_store_counted(&roots[6], hash_of(&roots[0])->keys[i]);
    mv_store_counted(&roots[5], hash_of(&roots[0])->vals[i]);
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    mrbbc_hash_set(&roots[2], &roots[6], &roots[3]);
  }
  mv_store_counted(dst, roots[2]);
  mrbbc_gc_leave(&frame);
}

/* Hash#transform_keys { |k| ... }: a new Hash of the block's keys with the same values, in order (a later pair whose new key
 * is an earlier one's replaces its value) */
RT_SHARED void hash_transform_keys(MV *dst, const MV *recv, const MV *blk) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 8);
  mv_store_counted(&roots[0], *recv);
  mv_store_counted(&roots[1], *blk);
  mrbbc_hash_new(&roots[2], 0);
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    mv_store_counted(&roots[6], hash_of(&roots[0])->vals[i]);
    mv_store_counted(&roots[5], hash_of(&roots[0])->keys[i]);
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    mrbbc_hash_set(&roots[2], &roots[3], &roots[6]);
  }
  mv_store_counted(dst, roots[2]);
  mrbbc_gc_leave(&frame);
}

/* Hash#invert: a new Hash of each value to its key (a later pair's key wins for a repeated value) */
RT_SHARED void hash_invert(MV *dst, const MV *recv) {
  MV r[2];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_HASH) no_method("invert", recv);
  mrbbc_gc_enter(&frame, r, 2);
  mv_store_counted(&r[0], *recv);
  mrbbc_hash_new(&r[1], hash_of(&r[0])->len);
  for (i = 0; i < hash_of(&r[0])->len; i++) {
    MV k = hash_of(&r[0])->vals[i], v = hash_of(&r[0])->keys[i];
    mrbbc_hash_set(&r[1], &k, &v);
  }
  mv_store_counted(dst, r[1]);
  mrbbc_gc_leave(&frame);
}
