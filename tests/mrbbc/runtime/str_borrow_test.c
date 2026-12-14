/* Borrowed Strings (mrbbc_str_new_static): the bytes stay where they are, a long slice borrows them too, a short one is a
 * copy, and a change copies them first, leaving the original unchanged; mrbbc_each_borrowed reports the live borrows. Runs
 * under mrbbc_run, as the program does. */
#include <stdio.h>
#include <string.h>

#include "mrbrt.h"

static int failures = 0;

static void check(int ok, const char *what) {
  if (!ok) {
    printf("FAIL %s\n", what);
    failures++;
  }
}

/* The lowered module defines the program's methods. This test has none. */
void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id;
  (void)ret;
  (void)argv;
  (void)blk;
  (void)argc;
  mrbbc_raise("NotImplementedError", "str_borrow_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret;
  (void)blk;
  (void)argv;
  (void)argc;
  mrbbc_raise("NotImplementedError", "str_borrow_test has no program blocks");
}

static const char *bytes_of(const MV *v, long *n) {
  const char *p = NULL;
  mrbbc_str_view(v, &p, n);
  return p;
}

/* BORROWED_WALK: what mrbbc_each_borrowed reported */
typedef struct Seen {
  const char *rom;
  int whole, slice, other, foreign, foreign_other;
} Seen;
static const char domain_a = 0, domain_b = 0;
static int payload_a, payload_b;

static void seen_str(const char *p, long n, void *ctx) {
  Seen *s = ctx;
  if (p == s->rom && n == 62) s->whole++;
  else if (p == s->rom + 1 && n == 60) s->slice++;
  else s->other++;
}

static void seen_foreign(void *data, void *ctx) {
  Seen *s = ctx;
  if (data == &payload_a) s->foreign++;
  else s->foreign_other++;
}

static Seen walk(const char *rom) {
  Seen s;
  memset(&s, 0, sizeof s);
  s.rom = rom;
  mrbbc_each_borrowed(seen_str, &domain_a, seen_foreign, &s);
  return s;
}

static void body(MV *ret) {
  static const char rom[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
  MV fr[8];
  MrbbcGCFrame gf;
  long n;
  const char *p;

  (void)ret;
  mrbbc_gc_enter(&gf, fr, 8);
  mrbbc_str_new_static(&fr[0], rom, 62);
  p = bytes_of(&fr[0], &n);
  check(p == rom && n == 62, "a borrowed String keeps its bytes where they are");

  /* byteslice(1, 60): long enough to borrow, so its bytes are rom's */
  mrbbc_int_new(&fr[1], 1);
  mrbbc_int_new(&fr[2], 60);
  mrbbc_str_idx(&fr[3], &fr[0], &fr[1], 2, &fr[2], MRBBC_S_BYTESLICE);
  p = bytes_of(&fr[3], &n);
  check(p == rom + 1 && n == 60, "a long slice of a borrowed String borrows its bytes");

  /* byteslice(2, 3): short, a copy */
  mrbbc_int_new(&fr[1], 2);
  mrbbc_int_new(&fr[2], 3);
  mrbbc_str_idx(&fr[4], &fr[0], &fr[1], 2, &fr[2], MRBBC_S_BYTESLICE);
  p = bytes_of(&fr[4], &n);
  check(p != rom + 2 && n == 3 && memcmp(p, "234", 3) == 0, "a short slice is a copy");

  /* a change of the borrowed slice copies its bytes first */
  mrbbc_str_append(&fr[3], "!", 1);
  p = bytes_of(&fr[3], &n);
  check(n == 61 && p != rom + 1 && memcmp(p, rom + 1, 60) == 0 && p[60] == '!' && rom[61] == 'Z',
        "appending to a borrowed slice copies its bytes and leaves them unchanged");
  /* to_sym of a borrowed String: its bytes have no NUL after them, so the name is its own n bytes, not what follows */
  mrbbc_str_new_static(&fr[5], rom + 10, 5);  /* "abcde", then "fgh..." in rom */
  mrbbc_intern(&fr[6], &fr[5]);
  check(strcmp(mrbbc_sym_name(mrbbc_sym_index(&fr[6])), "abcde") == 0, "to_sym of a borrowed String names its own bytes");
  mrbbc_str_new(&fr[7], "abcde", 5);
  mrbbc_intern(&fr[7], &fr[7]);
  check(mrbbc_sym_index(&fr[6]) == mrbbc_sym_index(&fr[7]), "to_sym of a borrowed String is the same Symbol as its bytes'");
  mrbbc_gc_collect();
  p = bytes_of(&fr[0], &n);
  check(p == rom && n == 62, "a collection keeps a borrowed String's bytes where they are");

  /* BORROWED_WALK: the live borrows (the String and a long slice of it, not the copies) and the foreign values of the domain */
  mrbbc_int_new(&fr[1], 1);
  mrbbc_int_new(&fr[2], 60);
  mrbbc_str_idx(&fr[5], &fr[0], &fr[1], 2, &fr[2], MRBBC_S_BYTESLICE);
  mrbbc_foreign_new(&fr[6], &domain_a, &payload_a, NULL);
  mrbbc_foreign_new(&fr[7], &domain_b, &payload_b, NULL);
  {
    Seen s = walk(rom);
    check(s.whole == 1 && s.slice == 1 && s.other == 0, "the walk reports each live borrowed String, and no copy");
    check(s.foreign == 1 && s.foreign_other == 0, "the walk reports the foreign values of the domain only");
  }
  mrbbc_set_nil(&fr[5]);
  mrbbc_set_nil(&fr[6]);
  {
    Seen s = walk(rom);
    check(s.whole == 1 && s.slice == 0 && s.foreign == 0, "the walk collects first: a dropped borrow is not reported");
  }
  mrbbc_gc_leave(&gf);
}

int main(void) {
  MV ret = MRBBC_NIL_INIT;
  mrbbc_progname = "str_borrow_test";
  mrbbc_run(body, &ret);
  if (failures != 0) return 1;
  puts("str_borrow_test: ok");
  return 0;
}
