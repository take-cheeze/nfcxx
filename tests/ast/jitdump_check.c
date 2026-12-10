/* Checks a perf jitdump the nfcast JIT wrote (NFCAST_JIT_PERF=dump; tests/ast/run.sh; docs/notes/ast.md, "JIT", "perf"):
 *   jitdump_check FILE NAME LINE...
 * The header is version 1 for x86-64; the records are code loads (id 0), each with its code bytes, and debug infos (id 2), each
 * just before the load of its address with entries inside its code in ascending order; the records fill the file exactly. A load
 * named NAME must exist, and its debug info must name each LINE (and no line outside them). Prints the loads and their lines.
 */
#define _POSIX_C_SOURCE 200809L /* strnlen */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *m) {
  fprintf(stderr, "jitdump_check: %s\n", m);
  return 1;
}

static uint32_t u32(const unsigned char *p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}
static uint64_t u64(const unsigned char *p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}

int main(int argc, char **argv) {
  FILE *f;
  unsigned char *d;
  long n;
  size_t off;
  int found = 0, want_n = argc - 3, k;
  uint64_t dbg_addr = 0;
  int have_dbg = 0;
  unsigned seen[64];
  int nseen = 0;
  if (argc < 3) return fail("usage: jitdump_check FILE NAME LINE...");
  f = fopen(argv[1], "rb");
  if (!f) return fail("cannot open the dump");
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  fseek(f, 0, SEEK_SET);
  d = malloc((size_t)n + 1);
  if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) return fail("cannot read the dump");
  fclose(f);
  if (n < 40 || u32(d) != 0x4A695444u || u32(d + 4) != 1 || u32(d + 8) != 40 || u32(d + 12) != 62) return fail("bad header");
  for (off = 40; off < (size_t)n;) {
    uint32_t id, size;
    if (off + 16 > (size_t)n) return fail("truncated record header");
    id = u32(d + off);
    size = u32(d + off + 4);
    if (size < 16 || off + size > (size_t)n) return fail("bad record size");
    if (id == 2) {
      uint64_t addr = u64(d + off + 16), ne = u64(d + off + 24), e, last = 0;
      size_t p = off + 32;
      int lines = 0;
      nseen = 0;
      for (e = 0; e < ne; e++) {
        uint64_t a;
        unsigned line;
        if (p + 16 > off + size) return fail("truncated debug entry");
        a = u64(d + p);
        line = u32(d + p + 8);
        p += 16;
        if (a < addr || a < last) return fail("debug entries out of order");
        last = a;
        while (p < off + size && d[p]) p++;
        if (p >= off + size) return fail("unterminated file name");
        p++;
        for (k = 0; k < nseen; k++)
          if (seen[k] == line) break;
        if (k == nseen && nseen < 64) seen[nseen++] = line;
        lines++;
      }
      if (p != off + size) return fail("debug record size");
      dbg_addr = addr;
      have_dbg = lines > 0;
    } else if (id == 0) {
      uint64_t addr, csize;
      const char *name;
      size_t nl;
      if (size < 56) return fail("short code load");
      addr = u64(d + off + 32);
      csize = u64(d + off + 40);
      name = (const char *)d + off + 56;
      nl = strnlen(name, size - 56);
      if (56 + nl + 1 + csize != size) return fail("code load size");
      if (have_dbg && dbg_addr != addr) return fail("debug info for another address");
      printf("%s: %llu bytes, lines", name, (unsigned long long)csize);
      for (k = 0; k < (have_dbg ? nseen : 0); k++) printf(" %u", seen[k]);
      printf("\n");
      if (strcmp(name, argv[2]) == 0) {
        int i, j;
        if (!have_dbg) return fail("the loop has no debug info");
        for (i = 0; i < want_n; i++) {
          unsigned want = (unsigned)atoi(argv[3 + i]);
          for (j = 0; j < nseen; j++)
            if (seen[j] == want) break;
          if (j == nseen) return fail("a line is missing from the debug info");
        }
        for (j = 0; j < nseen; j++) {
          for (i = 0; i < want_n; i++)
            if ((unsigned)atoi(argv[3 + i]) == seen[j]) break;
          if (i == want_n) return fail("the debug info names a line outside the loop");
        }
        found = 1;
      }
      have_dbg = 0;
    } else {
      return fail("unexpected record id");
    }
    off += size;
  }
  free(d);
  if (!found) return fail("no load of that name");
  printf("jitdump_check: ok\n");
  return 0;
}
