/* mrbrt_gem_enum_lazy.c: the builtins of mruby-enum-lazy (Enumerator::Lazy), a part of the runtime (mrbrt_internal.h).
 * mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build without the gem leaves
 * out. */
#include "mrbrt_internal.h"

/* ---- Enumerator::Lazy (lazy, and its map, select, filter, reject, filter_map, take_while, take, each_slice, first, to_a,
 * force, each and find) ----
 * recv.lazy of an Array, a Hash (its [key, value] pairs) or a Range of Integers (an endless one too) is an instance of the
 * builtin class Enumerator::Lazy with the source in its hidden ivar "src" and its stages in "ops", an Array of [code, block
 * or count] pairs; each stage method gives a new Lazy with one more. first, first(n), to_a, force, each and find run the
 * elements through the stages one at a time, as CRuby's, and stop once they have what they need (a take that has taken its
 * count, a take_while whose block is falsy, or the count of first): a block runs only for the elements that reach it. */
RT_SHARED int lazy_value(const MV *v) { return tag_of(v) == MRBBC_OBJ && obj_of(v)->cls == builtin_cls(BC_LAZY); }

static void lazy_new(MV *dst, const MV *src, const MV *ops) {
  MV roots[3];
  MrbbcGCFrame frame;
  MObj *o;
  MClass *cls;
  mrbbc_gc_enter(&frame, roots, 3);
  mv_fstore(&roots[0], *src);
  mv_fstore(&roots[1], *ops);
  cls = builtin_cls(BC_LAZY);  /* made (allocated) before the object, which nothing roots yet */
  o = obj_new(cls);
  set_obj(&roots[2], MRBBC_OBJ, o);
  mrbbc_setiv(&roots[2], "src", &roots[0]);
  mrbbc_setiv(&roots[2], "ops", &roots[1]);
  mv_fstore(dst, roots[2]);
  mrbbc_gc_leave(&frame);
}

/* the Lazy over the values that recv's each yields */
static void lazy_of_each(MV *dst, const MV *recv) {
  MV roots[2];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, roots, 2);
  enum_each_of(&roots[0], recv);
  mv_fstore(&roots[1], new_ary_value(0));
  lazy_new(dst, &roots[0], &roots[1]);
  mrbbc_gc_leave(&frame);
}

/* recv.lazy */
RT_SHARED void lazy_of(MV *dst, const MV *recv) {
  MV roots[2];
  MrbbcGCFrame frame;
  if (lazy_value(recv)) {
    mv_fstore(dst, *recv);
    return;
  }
  if (tag_of(recv) == MRBBC_RANGE) {
    const MRange *r = (const MRange *)ptr_of(recv);
    if (tag_of(&r->first) == MRBBC_INT && tag_of(&r->last) == MRBBC_FLT && flt_of(&r->last) > 1e300) {
      /* 1..Float::INFINITY has no end, as 1.. */
      MV none = nil_value();
      mrbbc_gc_enter(&frame, roots, 1);
      mv_fstore(&roots[0], none);
      mrbbc_range_new(&roots[0], &r->first, &none, 0);
      lazy_of(dst, &roots[0]);
      mrbbc_gc_leave(&frame);
      return;
    }
    if (tag_of(&r->first) != MRBBC_INT || (tag_of(&r->last) != MRBBC_INT && tag_of(&r->last) != MRBBC_NIL)) {
      lazy_of_each(dst, recv);
      return;
    }
  } else if (enumobj_value(recv)) {
    /* a to_enum Enumerator: its producer runs as the Lazy is consumed, a value at a time (enumobj_walk) */
  } else if (tag_of(recv) != MRBBC_ARY && tag_of(recv) != MRBBC_HASH) {
    if (!enum_each_source(recv)) no_method("lazy", recv);
    lazy_of_each(dst, recv);
    return;
  }
  mrbbc_gc_enter(&frame, roots, 1);
  mv_fstore(&roots[0], new_ary_value(0));
  lazy_new(dst, recv, &roots[0]);
  mrbbc_gc_leave(&frame);
}

RT_SHARED void lazy_add(MV *dst, const MV *lz, int op, const MV *val) { lazy_add_named(dst, lz, op, val, NULL, NULL); }

/* a stage with the name and the arguments that inspect shows (NULL: the op's own) */
RT_SHARED void lazy_add_named(MV *dst, const MV *lz, int op, const MV *val, const MV *name, const MV *args) {
  MV roots[4];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 4);
  mv_fstore(&roots[0], *lz);
  mv_fstore(&roots[3], *val);
  mrbbc_getiv(&roots[1], &roots[0], "ops");
  mv_fstore(&roots[2], new_ary_value(ary_of(&roots[1])->len + 1));
  for (i = 0; i < ary_of(&roots[1])->len; i++) mrbbc_ary_push(&roots[2], &ary_of(&roots[1])->items[i]);
  mv_fstore(&roots[1], new_ary_value(2));
  {
    MV code = int_value(op);
    mrbbc_ary_push(&roots[1], &code);
  }
  mrbbc_ary_push(&roots[1], &roots[3]);
  if (name != NULL) {
    mrbbc_ary_push(&roots[1], name);
    mrbbc_ary_push(&roots[1], args);
  }
  mrbbc_ary_push(&roots[2], &roots[1]);
  mrbbc_getiv(&roots[1], &roots[0], "src");
  lazy_new(dst, &roots[1], &roots[2]);
  mrbbc_gc_leave(&frame);
}

/* A stage of the prelude's Enumerator::Lazy (closed_world_prelude.rb): the Array [name, arguments, block, own op or nil]. Without
 * an own op the block gives a step for each run: a lambda whose value for an element is the Array of the elements that go on.
 * 0 for any other value. */
RT_SHARED int lazy_stage(MV *dst, const MV *lz, const MV *stage) {
  static const struct { const char *name; int op; } own[] = {{"map", LZ_MAP}, {"select", LZ_SELECT}, {"reject", LZ_REJECT},
      {"filter_map", LZ_FILTER_MAP}, {"take_while", LZ_TAKE_WHILE}, {"drop_while", LZ_DROP_WHILE}, {"take", LZ_TAKE},
      {"each_slice", LZ_EACH_SLICE}, {"with_index", LZ_WITH_INDEX}};
  MV r[4];
  MrbbcGCFrame frame;
  size_t i;
  int op = LZ_STAGE;
  if (tag_of(stage) != MRBBC_ARY || ary_of(stage)->len != 4 || tag_of(&ary_of(stage)->items[0]) != MRBBC_SYM ||
      tag_of(&ary_of(stage)->items[1]) != MRBBC_ARY) return 0;
  if (tag_of(&ary_of(stage)->items[3]) == MRBBC_SYM)
    for (i = 0; i < sizeof own / sizeof own[0]; i++)
      if (strcmp(own[i].name, sym_of(&ary_of(stage)->items[3])) == 0) op = own[i].op;
  mrbbc_gc_enter(&frame, r, 4);
  for (i = 0; i < 4; i++) mv_fstore(&r[i], ary_of(stage)->items[i]);
  lazy_add_named(dst, lz, op, &r[2], &r[0], &r[1]);
  mrbbc_gc_leave(&frame);
  return 1;
}

/* Enumerator::Lazy#size: the source's, through the stages that keep the count (map, with_index, take); nil past any other */
RT_SHARED void lazy_size(MV *dst, const MV *lz) {
  MV src = nil_value(), ops = nil_value();
  long i;
  int64_t n = -1;
  int endless = 0;
  mrbbc_getiv(&src, lz, "src");
  mrbbc_getiv(&ops, lz, "ops");
  if (tag_of(&src) == MRBBC_ARY) {
    n = ary_of(&src)->len;
  } else if (tag_of(&src) == MRBBC_HASH) {
    n = hash_of(&src)->len;
  } else if (tag_of(&src) == MRBBC_RANGE) {
    const MRange *r = (const MRange *)ptr_of(&src);
    if (tag_of(&r->last) == MRBBC_NIL) endless = 1;
    else n = int_of(&r->last) - int_of(&r->first) + (r->exclude ? 0 : 1);
    if (n < 0) n = 0;
  }
  for (i = 0; i < ary_of(&ops)->len; i++) {
    const MAry *op = ary_of(&ary_of(&ops)->items[i]);
    const int code = (int)int_of(&op->items[0]);
    if (code == LZ_TAKE) {
      if (tag_of(&op->items[1]) == MRBBC_INT && (endless || n > int_of(&op->items[1]))) {
        n = int_of(&op->items[1]);
        endless = 0;
      }
    } else if (code != LZ_MAP && code != LZ_WITH_INDEX) {
      n = -1;
      endless = 0;
      break;
    }
  }
  if (endless) mv_fstore(dst, flt_value(HUGE_VAL));
  else mv_fstore(dst, n < 0 ? nil_value() : int_value(n));
}

/* The run of a Lazy: roots[0] its ops, roots[1] the result Array (or nil), roots[2] the each block (or nil), roots[3] the
 * per-stage state (an Array: a take's count so far, an each_slice's buffer). */
typedef struct LazyRun {
  MV roots[4];
  long limit; /* the count the result stops at (-1: none) */
} LazyRun;

enum { LZ_GO = 0, LZ_FULL = 1, LZ_UNWIND = 2, LZ_END = 3 }; /* LZ_END + i: stage i ended the source */

static int lazy_yield(MV *out, const MV *blk, const MV *v) {
  MV argv[2];
  int mark;
  if (tag_of(blk) == MRBBC_BLK) mrbbc_blk_args(argv, blk);
  else argv[0] = nil_value();  /* a Symbol block (&:name) */
  mv_store_counted(&argv[1], *v);
  mark = gc_protect(&argv[1]);
  gc_protect(&argv[0]);
  mrbbc_yield(out, blk, argv, 1);
  gc_unprotect(mark);
  return mrbbc_unwinding();
}

static int lazy_push(LazyRun *run, long i, const MV *v) {
  MV roots[3];
  MrbbcGCFrame frame;
  int rc = LZ_GO;
  long nops = ary_of(&run->roots[0])->len;
  mrbbc_gc_enter(&frame, roots, 3);
  mv_fstore(&roots[0], *v);
  if (i == nops) {
    if (tag_of(&run->roots[2]) != MRBBC_NIL) {
      if (lazy_yield(&roots[1], &run->roots[2], &roots[0])) rc = LZ_UNWIND;
    } else {
      mrbbc_ary_push(&run->roots[1], &roots[0]);
      if (run->limit >= 0 && ary_of(&run->roots[1])->len >= run->limit) rc = LZ_FULL;
    }
    mrbbc_gc_leave(&frame);
    return rc;
  }
  {
    const MV *pair = &ary_of(&run->roots[0])->items[i];
    int op = (int)int_of(&ary_of(pair)->items[0]);
    mv_fstore(&roots[2], ary_of(pair)->items[1]);
    switch (op) {
      case LZ_MAP:
      case LZ_SELECT:
      case LZ_REJECT:
      case LZ_FILTER_MAP:
      case LZ_TAKE_WHILE: {
        int truth;
        if (lazy_yield(&roots[1], &roots[2], &roots[0])) { rc = LZ_UNWIND; break; }
        truth = mrbbc_truthy_ptr(&roots[1]);
        if (op == LZ_MAP || (op == LZ_FILTER_MAP && truth)) rc = lazy_push(run, i + 1, &roots[1]);
        else if ((op == LZ_SELECT && truth) || (op == LZ_REJECT && !truth) || (op == LZ_TAKE_WHILE && truth))
          rc = lazy_push(run, i + 1, &roots[0]);
        else if (op == LZ_TAKE_WHILE) rc = LZ_END + (int)i;
        break;
      }
      case LZ_DROP_WHILE: {
        MV *done = &ary_of(&run->roots[3])->items[i];
        if (int_of(done)) {
          rc = lazy_push(run, i + 1, &roots[0]);
        } else {
          if (lazy_yield(&roots[1], &roots[2], &roots[0])) { rc = LZ_UNWIND; break; }
          if (!mrbbc_truthy_ptr(&roots[1])) {
            mv_set_counted(done, int_value(1));
            rc = lazy_push(run, i + 1, &roots[0]);
          }
        }
        break;
      }
      case LZ_TAKE: {
        MV *count = &ary_of(&run->roots[3])->items[i];
        int64_t taken = int_of(count) + 1;
        mv_set_counted(count, int_value(taken));
        rc = lazy_push(run, i + 1, &roots[0]);
        if (rc == LZ_GO && taken >= int_of(&roots[2])) rc = LZ_END + (int)i;
        break;
      }
      case LZ_WITH_INDEX: {
        /* each_with_index / with_index(offset) without a block: the pair [value, index] goes on (the stage's value is the offset) */
        MV *idx = &ary_of(&run->roots[3])->items[i];
        int64_t at = int_of(idx);
        mv_set_counted(idx, int_value(at + 1));
        mv_fstore(&roots[1], new_ary_value(2));
        mrbbc_ary_push(&roots[1], &roots[0]);
        {
          const MV *off = tag_of(&roots[2]) == MRBBC_ARY ? &ary_of(&roots[2])->items[0] : &roots[2];
          MV n = int_value(at + (tag_of(off) == MRBBC_INT ? int_of(off) : 0));
          mrbbc_ary_push(&roots[1], &n);
        }
        if (tag_of(&roots[2]) == MRBBC_ARY) {  /* (with_index { |value, index| }: the value goes on) */
          MV out = nil_value();
          int m2 = gc_protect(&out), left = lazy_yield(&out, &ary_of(&roots[2])->items[1], &roots[1]);
          gc_unprotect(m2);
          rc = left ? LZ_UNWIND : lazy_push(run, i + 1, &roots[0]);
          break;
        }
        rc = lazy_push(run, i + 1, &roots[1]);
        break;
      }
      case LZ_EACH_SLICE: {
        MV *buf = &ary_of(&run->roots[3])->items[i];
        if (tag_of(buf) == MRBBC_NIL) {
          mv_fstore(&roots[1], new_ary_value(4));
          mv_set_counted(&ary_of(&run->roots[3])->items[i], roots[1]);
          buf = &ary_of(&run->roots[3])->items[i];
        }
        mrbbc_ary_push(buf, &roots[0]);
        buf = &ary_of(&run->roots[3])->items[i];
        if (ary_of(buf)->len >= int_of(&roots[2])) {
          mv_fstore(&roots[1], *buf);
          mv_set_counted(&ary_of(&run->roots[3])->items[i], nil_value());
          rc = lazy_push(run, i + 1, &roots[1]);
        }
        break;
      }
      case LZ_STAGE: {
        long k;
        if (lazy_yield(&roots[1], &ary_of(&run->roots[3])->items[i], &roots[0])) { rc = LZ_UNWIND; break; }
        for (k = 0; rc == LZ_GO && tag_of(&roots[1]) == MRBBC_ARY && k < ary_of(&roots[1])->len; k++) {
          mv_fstore(&roots[2], ary_of(&roots[1])->items[k]);
          rc = lazy_push(run, i + 1, &roots[2]);
        }
        break;
      }
      default:
        mrbbc_raise("NotImplementedError", "this stage of Enumerator::Lazy is not lowered yet");
    }
  }
  mrbbc_gc_leave(&frame);
  return rc;
}

/* the end of the source (or of stage from - 1's): each_slice buffers after it pass their last, shorter slice on */
static int lazy_flush(LazyRun *run, long from) {
  long i, nops = ary_of(&run->roots[0])->len;
  for (i = from; i < nops; i++) {
    if (int_of(&ary_of(&ary_of(&run->roots[0])->items[i])->items[0]) != LZ_EACH_SLICE) continue;
    MV *buf = &ary_of(&run->roots[3])->items[i];
    if (tag_of(buf) == MRBBC_ARY && ary_of(buf)->len > 0) {
      MV slice = *buf;
      int mark = gc_protect(&slice), rc;
      mv_set_counted(&ary_of(&run->roots[3])->items[i], nil_value());
      rc = lazy_push(run, i + 1, &slice);
      gc_unprotect(mark);
      if (rc == LZ_FULL || rc == LZ_UNWIND) return rc;
      if (rc >= LZ_END) return lazy_flush(run, rc - LZ_END + 1);
    }
  }
  return LZ_GO;
}

/* the callback of an Enumerator source: each value goes through the stages; the walk stops once they are done */
typedef struct LazyWalk {
  LazyRun *run;
  int rc;
} LazyWalk;

static int lazy_walk_fn(EnumWalk *w, const MV *item) {
  LazyWalk *lw = w->ctx;
  lw->rc = lazy_push(lw->run, 0, item);
  if (lw->rc == LZ_GO) return 0;
  return lw->rc == LZ_UNWIND ? 2 : 1;
}

/* Runs the Lazy: into an Array of at most limit elements (-1: all; one: the first element or nil instead), or yielding each
 * to each_blk (the value is then nil; the caller gives the receiver) */
RT_SHARED void lazy_force(MV *dst, const MV *lz, long limit, const MV *each_blk, int one) {
  LazyRun run;
  MrbbcGCFrame frame;
  MV src;
  long i, nops;
  int rc = LZ_GO, mark;
  mrbbc_gc_enter(&frame, run.roots, 4);
  mrbbc_getiv(&run.roots[0], lz, "ops");
  mv_fstore(&run.roots[1], new_ary_value(0));
  mv_fstore(&run.roots[2], each_blk != NULL ? *each_blk : nil_value());
  run.limit = limit;
  nops = ary_of(&run.roots[0])->len;
  mv_fstore(&run.roots[3], new_ary_value(nops));
  for (i = 0; i < nops; i++) {
    MV none = int_value(0);
    const MV *pair = &ary_of(&run.roots[0])->items[i];
    if (int_of(&ary_of(pair)->items[0]) == LZ_EACH_SLICE) none = nil_value();
    if (int_of(&ary_of(pair)->items[0]) == LZ_STAGE) {
      /* this run's step (an exception out of the maker leaves through the caller) */
      MV step = nil_value();
      int m2 = gc_protect(&step);
      mrbbc_call_block(&step, &ary_of(pair)->items[1], &none, 0);
      mrbbc_ary_push(&run.roots[3], &step);
      gc_unprotect(m2);
      continue;
    }
    mrbbc_ary_push(&run.roots[3], &none);
  }
  mrbbc_getiv(&src, lz, "src");
  mark = gc_protect(&src);
  if (limit == 0) rc = LZ_FULL;
  for (i = 0; i < nops && rc == LZ_GO; i++) {  /* a take(0) ends the source before the first element */
    const MV *pair = &ary_of(&run.roots[0])->items[i];
    if (int_of(&ary_of(pair)->items[0]) == LZ_TAKE && int_of(&ary_of(pair)->items[1]) == 0) rc = LZ_END + (int)i;
  }
  if (rc == LZ_GO) {
    if (tag_of(&src) == MRBBC_RANGE) {
      const MRange *r = (const MRange *)ptr_of(&src);
      int64_t k = int_of(&r->first), last = 0;
      int endless = tag_of(&r->last) == MRBBC_NIL;
      if (!endless) last = int_of(&r->last) - (r->exclude ? 1 : 0);
      for (; rc == LZ_GO && (endless || k <= last); k++) {
        MV item = int_value(k);
        rc = lazy_push(&run, 0, &item);
      }
    } else if (enumobj_value(&src)) {
      LazyWalk lw;
      EnumWalk w;
      MV scratch = nil_value();
      int m2 = gc_protect(&scratch);
      lw.run = &run;
      lw.rc = LZ_GO;
      w.fn = lazy_walk_fn;
      w.value = NULL;
      w.ctx = &lw;
      enumobj_walk(&scratch, &src, &w);
      gc_unprotect(m2);
      rc = lw.rc;
      if (rc == LZ_GO && mrbbc_unwinding()) rc = LZ_UNWIND;
    } else if (tag_of(&src) == MRBBC_ARY) {
      for (i = 0; rc == LZ_GO && i < ary_of(&src)->len; i++) {
        MV item = ary_of(&src)->items[i];
        rc = lazy_push(&run, 0, &item);
      }
    } else {
      for (i = 0; rc == LZ_GO && i < hash_of(&src)->len; i++) {
        MV pair = new_ary_value(2);
        int m2 = gc_protect(&pair);
        mrbbc_ary_push(&pair, &hash_of(&src)->keys[i]);
        mrbbc_ary_push(&pair, &hash_of(&src)->vals[i]);
        rc = lazy_push(&run, 0, &pair);
        gc_unprotect(m2);
      }
    }
  }
  if (rc == LZ_GO) rc = lazy_flush(&run, 0);
  else if (rc >= LZ_END) rc = lazy_flush(&run, rc - LZ_END + 1);
  gc_unprotect(mark);
  if (rc == LZ_UNWIND && each_blk == NULL) {
    /* a break or a return out of a stage's block while first, to_a or force runs it: the call that took the block has
     * returned (CRuby's break is LocalJumpError there too; its return would leave the block's method, which the lowering's
     * first and to_a do not check for) */
    int brk = unwind_break;
    unwind_pending = 0;
    unwind_break = 0;
    unwind_home = NULL;
    mrbbc_raise("LocalJumpError", brk ? "break from proc-closure" : "a return out of a block of Enumerator::Lazy is not lowered yet");
  }
  if (rc != LZ_UNWIND) {
    if (each_blk != NULL) mv_fstore(dst, nil_value());
    else if (one) mv_fstore(dst, ary_of(&run.roots[1])->len > 0 ? ary_of(&run.roots[1])->items[0] : nil_value());
    else mv_fstore(dst, run.roots[1]);
  }
  mrbbc_gc_leave(&frame);
}

