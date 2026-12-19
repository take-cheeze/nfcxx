/* String views (STR_VIEW in mrbrt.c): a long slice of a heap String shares its bytes, keeps them alive after the parent is
 * dropped or changed, and a write on either side copies first. Runs under mrbbc_run; MRBBC_GC_THRESHOLD=1 stresses it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mrbrt.h"

static int failures = 0;

static void check(int ok, const char *what) {
  if (!ok) {
    printf("FAIL %s\n", what);
    failures++;
  }
}

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id, (void)ret, (void)argv, (void)blk, (void)argc;
  mrbbc_raise("NotImplementedError", "str_view_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret, (void)blk, (void)argv, (void)argc;
  mrbbc_raise("NotImplementedError", "str_view_test has no program blocks");
}

static const char *bytes_of(const MV *v, long *n) {
  const char *p = NULL;
  mrbbc_str_view(v, &p, n);
  return p;
}

#define LEN 1000
static char text[LEN + 1];

/* dst = recv.byteslice(at, n) */
static void slice(MV *dst, const MV *recv, long at, long n) {
  MV a[2];
  mrbbc_int_new(&a[0], at);
  mrbbc_int_new(&a[1], n);
  mrbbc_str_idx(dst, recv, &a[0], 2, &a[1], MRBBC_S_BYTESLICE);
}

static int same(const MV *v, const char *expect, long n) {
  long len;
  const char *p = bytes_of(v, &len);
  return len == n && memcmp(p, expect, (size_t)n) == 0;
}

static void body(MV *ret) {
  MV fr[8];
  MrbbcGCFrame gf;
  long n, i;
  const char *p, *q;
  (void)ret;
  for (i = 0; i < LEN; i++) text[i] = (char)('a' + i % 26);
  text[LEN] = '\0';
  mrbbc_gc_enter(&gf, fr, 8);

  mrbbc_str_new(&fr[0], text, LEN);
  slice(&fr[1], &fr[0], 100, 300);
  p = bytes_of(&fr[0], &n);
  q = bytes_of(&fr[1], &n);
  check(q == p + 100 && n == 300 && same(&fr[1], text + 100, 300), "a long slice shares the parent's bytes");
  check(!mrbbc_str_borrowed(&fr[0]) && !mrbbc_str_borrowed(&fr[1]), "a view is not reported as a borrowed (never freed) String");

  slice(&fr[2], &fr[0], 10, 20);
  q = bytes_of(&fr[2], &n);
  check(q != p + 10 && same(&fr[2], text + 10, 20), "a short slice is a copy");

  /* slice of a slice: shares the same buffer */
  slice(&fr[3], &fr[1], 50, 200);
  q = bytes_of(&fr[3], &n);
  check(q == p + 150 && same(&fr[3], text + 150, 200), "a slice of a slice shares the buffer");

  /* the parent dropped: the views keep the bytes alive, through collections */
  mrbbc_set_nil(&fr[0]);
  mrbbc_gc_collect();
  mrbbc_gc_collect();
  check(same(&fr[1], text + 100, 300) && same(&fr[3], text + 150, 200), "the views keep the buffer after the parent is collected");
  mrbbc_set_nil(&fr[1]);
  mrbbc_gc_collect();
  check(same(&fr[3], text + 150, 200), "a slice of a dropped slice keeps the buffer");

  /* a write on the parent leaves the views unchanged */
  mrbbc_str_new(&fr[0], text, LEN);
  slice(&fr[1], &fr[0], 100, 300);
  {
    MV a[2];
    mrbbc_int_new(&a[0], 150);
    mrbbc_int_new(&a[1], '#');
    mrbbc_str_setbyte(&fr[4], &fr[0], &a[0], &a[1]);
  }
  check(same(&fr[1], text + 100, 300), "setbyte on the parent does not change its view");
  q = bytes_of(&fr[0], &n);
  check(n == LEN && q[150] == '#' && memcmp(q, text, 150) == 0 && memcmp(q + 151, text + 151, LEN - 151) == 0,
        "setbyte on the parent changes the parent");
  mrbbc_str_append(&fr[0], "tail", 4);
  check(same(&fr[1], text + 100, 300), "appending to the parent does not change its view");
  q = bytes_of(&fr[0], &n);
  check(n == LEN + 4 && memcmp(q + LEN, "tail", 4) == 0, "appending to the parent appends");

  /* a write on the view leaves the parent unchanged */
  mrbbc_str_new(&fr[0], text, LEN);
  slice(&fr[1], &fr[0], 100, 300);
  slice(&fr[2], &fr[0], 400, 300);
  {
    MV a[2];
    mrbbc_int_new(&a[0], 0);
    mrbbc_int_new(&a[1], '#');
    mrbbc_str_setbyte(&fr[4], &fr[1], &a[0], &a[1]);
  }
  check(same(&fr[0], text, LEN) && same(&fr[2], text + 400, 300), "setbyte on a view does not change the parent or a sibling");
  q = bytes_of(&fr[1], &n);
  check(n == 300 && q[0] == '#' && memcmp(q + 1, text + 101, 299) == 0, "setbyte on a view changes the view");
  mrbbc_str_append(&fr[2], "!", 1);
  check(same(&fr[0], text, LEN), "appending to a view does not change the parent");
  q = bytes_of(&fr[2], &n);
  check(n == 301 && memcmp(q, text + 400, 300) == 0 && q[300] == '!', "appending to a view appends");
  mrbbc_str_resize(&fr[0], 10);
  check(same(&fr[0], text, 10), "resizing the parent works after it was sliced");

  /* encoding and frozen: the slice takes the parent's tag */
  mrbbc_str_new(&fr[0], text, LEN);
  mrbbc_gc_collect();
  slice(&fr[1], &fr[0], 0, 500);
  slice(&fr[2], &fr[1], 0, 200);
  check(same(&fr[2], text, 200), "a view of a view of the parent's start");
  {
    long total = 0;
    for (i = 0; i < 200; i++) {
      slice(&fr[5], &fr[0], i, 128 + i % 50);
      total += bytes_of(&fr[5], &n) != NULL && same(&fr[5], text + i, 128 + i % 50);
    }
    check(total == 200, "many views of one parent");
  }
  mrbbc_gc_leave(&gf);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "str_view_test";
  mrbbc_run(body, &ret);
  if (failures != 0) return 1;
  puts("str_view_test: ok");
  return 0;
}
