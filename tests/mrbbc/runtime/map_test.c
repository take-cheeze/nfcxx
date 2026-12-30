/* A String that is a file mapped for writing (mrbbc_str_map_file): a store, a splice and a child of fork write the file; a
 * slice of it is a copy, which later writes leave alone; it cannot grow; and its end, at a collection, unmaps it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "mrbrt.h"

void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  (void)id; (void)ret; (void)argv; (void)blk; (void)argc;
  mrbbc_raise("NotImplementedError", "map_test has no program methods");
}

void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  (void)ret; (void)blk; (void)argv; (void)argc;
  mrbbc_raise("NotImplementedError", "map_test has no program blocks");
}

static const char *path;
static MV *mapped;

static void fail(const char *what) {
  fprintf(stderr, "map_test: %s\n", what);
  exit(1);
}

static void grow(void *data) {
  (void)data;
  mrbbc_str_append(mapped, "more", 4);
}

static void file_is(long at, const char *want, long n, const char *what) {
  char got[64];
  FILE *f = fopen(path, "rb");
  if (f == NULL || fseek(f, at, SEEK_SET) != 0 || fread(got, 1, (size_t)n, f) != (size_t)n) fail("the file cannot be read");
  fclose(f);
  if (memcmp(got, want, (size_t)n) != 0) fail(what);
}

static void body(MV *ret) {
  MV fr[6];
  MrbbcGCFrame f;
  MrbbcCallError error;
  const char *p;
  long size, i;
  pid_t pid;
  int status;
  (void)ret;
  for (i = 0; i < 6; i++) fr[i].w = MRBBC_W_NIL;
  mrbbc_gc_enter(&f, fr, 6);
  unlink(path);  /* (a file that is there keeps its bytes: the test's are of a new one) */
  if (!mrbbc_str_map_file(&fr[0], path, 100000)) {
    printf("map_test: skipped (no mapped Strings here)\n");
    exit(0);
  }
  mapped = &fr[0];
  if (!mrbbc_str_view(&fr[0], &p, &size) || size < 100000 || size % sysconf(_SC_PAGESIZE) != 0) fail("the String is not whole pages of the file");
  /* a packed word, in place */
  mrbbc_int_new(&fr[1], 8);
  mrbbc_int_new(&fr[2], 4);
  mrbbc_int_new(&fr[3], 0x64636261);
  if (!mrbbc_str_store(fr, 4)) fail("the store was not taken");
  file_is(8, "abcd", 4, "the store is not in the file");
  /* a splice of the same length, and a slice that is a copy */
  mrbbc_int_new(&fr[1], 4096);
  mrbbc_int_new(&fr[2], 200);
  mrbbc_str_idx(&fr[4], &fr[0], &fr[1], 2, &fr[2], MRBBC_S_BYTESLICE);
  mrbbc_str_new(&fr[3], "0123456789", 10);
  mrbbc_int_new(&fr[2], 10);
  mrbbc_str_bytesplice(&fr[5], &fr[0], &fr[1], &fr[2], &fr[3]);
  file_is(4096, "0123456789", 10, "the splice is not in the file");
  if (!mrbbc_str_view(&fr[4], &p, &size)) fail("the slice is no String");
  if (size != 200) fail("the slice is not 200 bytes");
  if (p[0] != 0 || p[9] != 0) fail("a slice saw a later write");
  if (!mrbbc_str_view(&fr[0], &p, &size) || memcmp(p + 4096, "0123456789", 10) != 0) fail("the String lost a write to a slice");
  /* a child of fork writes the same file */
  pid = fork();
  if (pid == 0) {
    mrbbc_int_new(&fr[1], 50000);
    mrbbc_int_new(&fr[2], 8);
    mrbbc_int_new(&fr[3], 0x3837363534333231LL);
    _exit(mrbbc_str_store(fr, 8) ? 0 : 1);
  }
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) fail("the child did not store");
  file_is(50000, "12345678", 8, "the child's store is not in the file");
  if (memcmp(p + 50000, "12345678", 8) != 0) fail("the child's store is not in the String");
  /* it cannot grow, and is as it was after the refusal */
  if (mrbbc_protect(grow, NULL, &error) != 0 || strcmp(error.kind, "RuntimeError") != 0) fail("the String grew");
  if (!mrbbc_str_view(&fr[0], &p, &size) || memcmp(p + 8, "abcd", 4) != 0) fail("the refusal changed the String");
  /* its end unmaps it: collections after it is dropped, with other Strings made meanwhile */
  for (i = 0; i < 6; i++) mrbbc_set_nil(&fr[i]);
  for (i = 0; i < 3; i++) {
    mrbbc_gc_collect();
    mrbbc_str_new(&fr[1], "after", 5);
  }
  file_is(8, "abcd", 4, "the file lost a write at the String's end");
  mrbbc_gc_leave(&f);
}

int main(int argc, char **argv) {
  MV ret = MRBBC_NIL_INIT;
  if (argc < 2) return 2;
  path = argv[1];
  mrbbc_progname = "map_test";
  mrbbc_run(body, &ret);
  printf("map_test: ok\n");
  return 0;
}
