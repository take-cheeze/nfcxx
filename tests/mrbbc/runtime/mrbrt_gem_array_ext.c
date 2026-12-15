/* mrbrt_gem_array_ext.c: builtins of mruby-array-ext (Array#fill), a part of the runtime (mrbrt_internal.h). mrbrt.c
 * #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build without the gem leaves out. The
 * gem's other builtins share their dispatch with core methods and stay in mrbrt.c. */
#include "mrbrt_internal.h"

/* Array#fill(obj[, start[, length]]), fill(obj, range) and the block forms fill { |i| }, fill(start[, length]) { |i| } and
 * fill(range) { |i| } (blk not NULL), as CRuby's rb_ary_fill: a negative start counts from the end (before the first
 * element is 0), a nil start is 0 and a nil length runs to the end, a span past the end grows the Array (nil first), a
 * negative length fills nothing. The block gets each index and its value is stored. The receiver. */
RT_SHARED void ary_fill(MV *dst, const MV *recv, const MV *args, long nargs, const MV *blk) {
  MV r[6];
  MrbbcGCFrame frame;
  const MV *rest = blk != NULL ? args : args + 1;
  long nrest = blk != NULL ? nargs : nargs - 1, len, i;
  int64_t beg, n, end;
  char msg[200];
  if (tag_of(recv) != MRBBC_ARY) no_method("fill", recv);
  if (blk != NULL ? nargs > 2 : (nargs < 1 || nargs > 3)) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %s)", nargs, blk != NULL ? "0..2" : "1..3");
    mrbbc_raise("ArgumentError", msg);
  }
  len = ary_of(recv)->len;
  if (nrest == 0) {
    beg = 0;
    n = len;
  } else if (nrest == 1 && tag_of(&rest[0]) == MRBBC_RANGE) {
    /* rb_range_beg_len with err 1: a start before the first element is RangeError; the end is not clamped */
    const MRange *range = (const MRange *)ptr_of(&rest[0]);
    int64_t e;
    range_need_int_bounds(&rest[0]);
    beg = tag_of(&range->first) == MRBBC_NIL ? 0 : int_of(&range->first);
    e = tag_of(&range->last) == MRBBC_NIL ? -1 : int_of(&range->last);
    if (beg < 0) {
      beg += len;
      if (beg < 0) {
        Buf b = BUF_INIT;
        inspect_value(&b, &rest[0]);
        snprintf(msg, sizeof msg, "%.*s out of range", (int)(b.n < 150 ? b.n : 150), b.p ? b.p : "");
        buf_release(&b);
        mrbbc_raise("RangeError", msg);
      }
    }
    if (e < 0) e += len;
    if (!range->exclude || tag_of(&range->last) == MRBBC_NIL) e++;
    n = e - beg;
    if (n < 0) n = 0;
  } else {
    beg = tag_of(&rest[0]) == MRBBC_NIL ? 0 : int_arg(&rest[0]);
    if (beg < 0) {
      beg += len;
      if (beg < 0) beg = 0;
    }
    n = (nrest == 2 && tag_of(&rest[1]) != MRBBC_NIL) ? int_arg(&rest[1]) : len - beg;
  }
  check_mutable(recv);
  if (n < 0) {
    mv_fstore(dst, *recv);
    return;
  }
  if (beg >= (1LL << 28) || n > (1LL << 28) - beg) mrbbc_raise("ArgumentError", "argument too big");
  end = beg + n;
  mrbbc_gc_enter(&frame, r, 6);
  mv_fstore(&r[0], *recv);
  mv_fstore(&r[1], blk != NULL ? *blk : args[0]);
  if (ary_of(&r[0])->len < end) {
    MAry *a = ary_of(&r[0]);
    ary_reserve(a, (long)end);
    for (i = a->len; i < end; i++) a->items[i] = nil_value();
    a->len = (long)end;
  }
  if (blk == NULL) {
    for (i = (long)beg; i < end; i++) mv_set_counted(&ary_of(&r[0])->items[i], r[1]);
  } else {
    r[2] = nil_value(); /* argv[0] of a yield; the index is r[3] */
    for (i = (long)beg; i < end; i++) {
      mv_fstore(&r[3], int_value(i));
      mrbbc_yield(&r[4], &r[1], &r[2], 1);
      if (mrbbc_unwinding()) break;
      if (i >= ary_of(&r[0])->len) break;
      mv_set_counted(&ary_of(&r[0])->items[i], r[4]);
    }
  }
  mv_fstore(dst, r[0]);
  mrbbc_gc_leave(&frame);
}
