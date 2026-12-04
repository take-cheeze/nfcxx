/* The fibers' test (tests/mrbbc/runtime/run.sh, and on 32-bit Arm by tests/mrbbc/runtime/fiber_arm.sh under qemu-arm): the
 * runtime's Fiber, driven from C as the lowered code drives it (mrbbc_hash_new_blk makes a fiber, mrbbc_fiber_resume,
 * mrbbc_fiber_yield, mrbbc_fiber_alive), so it runs where QBE has no backend. It checks values passed both ways, a yield
 * from deep C frames, doubles and integers that live across switches (the callee-saved registers, s16-s31 on Arm), two
 * fibers interleaved, an error raised in a fiber and raised again by its resume, resuming a dead fiber, and many suspended
 * fibers that the collector frees with their stacks.
 *
 *   fiber_test           the checks above; prints "fiber_test: ok"
 *   fiber_test overflow  a fiber that recurses past its stack: the switch after it aborts with "fiber stack overflow"
 *                        (heap stacks, not MRBBC_FIBER_GUARD_PAGE) */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "mrbrt.h"

/* the fiber stack size the runtime was built with (MRBBC_FIBER_STACK), for the overflow's depth */
#ifndef MRBBC_FIBER_TEST_STACK
#define MRBBC_FIBER_TEST_STACK (1L << 20)
#endif

static int failures = 0;

static void check(int ok, const char *what, long long got) {
  if (!ok) {
    fprintf(stderr, "fiber_test: FAILED: %s (got %lld)\n", what, got);
    failures++;
  }
}

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id;
  (void)ret;
  (void)argv;
  (void)blk;
  (void)argc;
  mrbbc_raise("NotImplementedError", "fiber_test has no program methods");
}

enum { BLK_COUNTER, BLK_RAISE, BLK_OVERFLOW, BLK_IDLE };

/* Fiber.yield(value): the value the next resume passes */
static void fiber_yield1(MV *dst, const MV *value) {
  MV argv[2];
  mrbbc_getconst(&argv[0], "Fiber");
  argv[1] = *value;
  mrbbc_fiber_yield(dst, argv, 1);
}

/* recurses depth frames, yields value from the bottom, and returns what the resume passed plus depth */
static long long __attribute__((noinline)) deep_yield(int depth, long long value) {
  volatile char pad[64];
  long long got;
  pad[0] = (char)depth;
  if (depth > 0) {
    got = deep_yield(depth - 1, value) + 1;
  } else {
    MV v, r;
    mrbbc_int_new(&v, value);
    fiber_yield1(&r, &v);
    got = mrbbc_int_require(&r);
  }
  return got + (pad[0] == (char)depth ? 0 : 1000000);
}

/* recurses until its frame is below limit (just past the low end of the fiber's stack), writing every frame as it goes, as a
 * call chain that overflows does */
static long long __attribute__((noinline)) overflow(const char *limit) {
  volatile char pad[32];
  memset((char *)pad, 0x7f, sizeof pad);
  return (const char *)pad > limit ? overflow(limit) + pad[17] : pad[3];
}

/* the blocks: BLK_COUNTER(n) yields n, n+10, n+20 from 40 C frames down, each resume's value coming back, and returns their
 * sum; doubles and integers it keeps across the switches must survive them */
void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  switch (mrbbc_blk_id(blk)) {
    case BLK_COUNTER: {
      long long n = argc > 0 ? mrbbc_int_require(&argv[1]) : 0, sum = 0, i;
      double x = 0.5 * (double)n, y = 1.25;
      for (i = 0; i < 3; i++) {
        sum += deep_yield(40, n + 10 * i) - 40;
        x = x * 2.0 + y;
        y = y + 0.5;
      }
      check(x == (((0.5 * (double)n * 2.0 + 1.25) * 2.0 + 1.75) * 2.0 + 2.25), "a double across the yields", (long long)x);
      mrbbc_int_new(ret, sum);
      return;
    }
    case BLK_RAISE: {
      MV v, r;
      mrbbc_int_new(&v, 7);
      fiber_yield1(&r, &v);
      mrbbc_raise("RuntimeError", "raised in the fiber");
    }
    case BLK_OVERFLOW: {
      MV v, r;
      /* the stack's top is a little above this frame (the fiber's first frames), so the limit is a little below its low
       * end, past the canary at most by those frames */
      mrbbc_int_new(&v, overflow((const char *)((uintptr_t)&v - MRBBC_FIBER_TEST_STACK)));
      fiber_yield1(&r, &v);
      mrbbc_set_nil(ret);
      return;
    }
    case BLK_IDLE: {
      MV v, r;
      mrbbc_int_new(&v, 1);
      fiber_yield1(&r, &v);
      mrbbc_set_nil(ret);
      return;
    }
  }
  mrbbc_raise("NotImplementedError", "fiber_test: no such block");
}

/* roots: the Fiber class, the blocks, the fibers, and the values passed */
#define cls fr[0]
#define blk fr[1]
#define fa fr[2]
#define fb fr[3]
#define argv0 fr[4] /* argv0, argv1: a resume's receiver and argument */
#define argv1 fr[5]
#define got fr[6]
#define self fr[7]
#define NROOTS 8

static long long resume1(MV *fr, const MV *fiber, long long arg) {
  argv0 = *fiber;
  mrbbc_int_new(&argv1, arg);
  mrbbc_fiber_resume(&got, &argv0, 1);
  return mrbbc_int_require(&got);
}

/* check that fiber.resume(arg) gives want */
static void expect_resume(MV *fr, const MV *fiber, long long arg, long long want, const char *what) {
  long long v = resume1(fr, fiber, arg);
  check(v == want, what, v);
}

static void resume_dead(void *data) {
  MV *fr = data;
  argv0 = fa;
  mrbbc_fiber_resume(&got, &argv0, 0);
}

static void resume_raising(void *data) {
  MV *fr = data;
  argv0 = fb;
  mrbbc_fiber_resume(&got, &argv0, 0);
}

static int overflow_mode = 0;

static void body(MV *ret) {
  MV fr[NROOTS];
  MrbbcGCFrame frame;
  MrbbcCallError err;
  double keep = 3.0;
  long long kept = 12345, i;
  int k;
  for (k = 0; k < NROOTS; k++) mrbbc_set_nil(&fr[k]);
  mrbbc_gc_enter(&frame, fr, NROOTS);
  mrbbc_getconst(&cls, "Fiber");
  if (overflow_mode) {
    mrbbc_block(&blk, NULL, BLK_OVERFLOW, &self, NULL, NULL);
    mrbbc_hash_new_blk(&fa, &cls, &blk);
    argv0 = fa;
    mrbbc_fiber_resume(&got, &argv0, 0);
    fprintf(stderr, "fiber_test: the overflow was not found\n");
    exit(1);
  }
  /* one fiber: values both ways, from 40 frames down */
  mrbbc_block(&blk, NULL, BLK_COUNTER, &self, NULL, NULL);
  mrbbc_hash_new_blk(&fa, &cls, &blk);
  expect_resume(fr, &fa, 5, 5, "the first yield");
  keep = keep * 1.5;
  expect_resume(fr, &fa, 100, 15, "the second yield");
  expect_resume(fr, &fa, 200, 25, "the third yield");
  expect_resume(fr, &fa, 300, 600, "the block's value");
  mrbbc_fiber_alive(&got, &fa);
  check(mrbbc_tag(&got) == MRBBC_FALSE, "alive? after the block returned", 1);
  check(!mrbbc_protect(resume_dead, fr, &err) && strcmp(err.kind, "FiberError") == 0, "resuming a dead fiber", 0);
  check(keep == 4.5 && kept == 12345, "the root's values across the switches", (long long)keep);
  /* two fibers interleaved */
  mrbbc_hash_new_blk(&fa, &cls, &blk);
  mrbbc_hash_new_blk(&fb, &cls, &blk);
  expect_resume(fr, &fa, 1, 1, "fiber a, first");
  expect_resume(fr, &fb, 2, 2, "fiber b, first");
  expect_resume(fr, &fb, 0, 12, "fiber b, second");
  expect_resume(fr, &fa, 0, 11, "fiber a, second");
  /* an error in a fiber is raised again by its resume */
  mrbbc_block(&blk, NULL, BLK_RAISE, &self, NULL, NULL);
  mrbbc_hash_new_blk(&fb, &cls, &blk);
  expect_resume(fr, &fb, 0, 7, "the raising fiber's yield");
  check(!mrbbc_protect(resume_raising, fr, &err) && strcmp(err.kind, "RuntimeError") == 0 &&
            strcmp(err.message, "raised in the fiber") == 0,
        "the error out of the resume", 0);
  mrbbc_fiber_alive(&got, &fb);
  check(mrbbc_tag(&got) == MRBBC_FALSE, "alive? after the block raised", 1);
  /* suspended fibers nothing references: the collector frees them and their stacks */
  mrbbc_block(&blk, NULL, BLK_IDLE, &self, NULL, NULL);
  for (i = 0; i < 300; i++) {
    mrbbc_hash_new_blk(&fb, &cls, &blk);
    expect_resume(fr, &fb, 0, 1, "an idle fiber's yield");
    if (i % 50 == 49) mrbbc_gc_collect();
  }
  mrbbc_fiber_alive(&got, &fa);
  check(mrbbc_tag(&got) == MRBBC_TRUE, "a suspended fiber that is referenced survives", 0);
  expect_resume(fr, &fa, 0, 21, "fiber a, third, after the collections");
  check(keep == 4.5 && kept == 12345, "the root's values at the end", (long long)kept);
  mrbbc_set_nil(ret);
  mrbbc_gc_leave(&frame);
}

int main(int argc, char **argv) {
  MV ret = {0};
  mrbbc_progname = "fiber_test";
  overflow_mode = argc > 1 && strcmp(argv[1], "overflow") == 0;
  mrbbc_run(body, &ret);
  if (failures != 0) return 1;
  puts("fiber_test: ok");
  return 0;
}
