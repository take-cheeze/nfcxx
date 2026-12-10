/* The nfcast JIT's data in the profile (tests/prof/sqlite.sh; docs/notes/profile-format.md, "JIT instruction samples"):
 *   jitchunk write   names a site with __nfcxx_prof_name, records two calls of it, and writes a JIT samples chunk (tid
 *                    0xFFFFFFFB, layout 1) with __nfcxx_prof_chunk: one loop of 6 code bytes in 2 instructions. Run with
 *                    NFCXX_PROFILE set.
 *   jitchunk check DB checks what prof2sql stored from that profile, the last run of DB: the site's name and calls, the
 *                    run's sample totals, the region (joined to its site), its code and its instruction rows.
 * The chunk is built here by hand, as export_jit_samples in lib/ast/nfcast_tier.cpp writes it, so prof2sql is tested without
 * the interpreter.
 */
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nfcxx_prof.h"

#define SITE 0x1234567u
static const char kSym[] = "nfcast_jit:t.lua:3:for";
static const char kName[] = "for loop at t.lua:3 in main chunk";
static const unsigned char kCode[6] = {0x48, 0x01, 0xc8, 0x48, 0x39, 0xc8}; /* add rax,rcx; cmp rax,rcx */

static unsigned char buf[512];
static size_t n;
static void put(const void *p, size_t k) {
  memcpy(buf + n, p, k);
  n += k;
}
static void u32(uint32_t v) { put(&v, 4); }
static void u64(uint64_t v) { put(&v, 8); }

static int write_profile(void) {
  if (!__nfcxx_prof_enabled()) {
    fprintf(stderr, "jitchunk: NFCXX_PROFILE is not set\n");
    return 1;
  }
  __nfcxx_prof_name(SITE, kSym);
  __nfcxx_prof_enter(SITE);
  __nfcxx_prof_exit(SITE);
  __nfcxx_prof_enter(SITE);
  __nfcxx_prof_exit(SITE);
  u32(1);    /* layout */
  u32(1);    /* regions */
  u64(10);   /* all samples */
  u64(7);    /* in the loops */
  u32(SITE); /* the region: site, seq, freed, bytes, instructions, symbol and name lengths, samples */
  u32(1);
  u32(1);
  u32(sizeof kCode);
  u32(2);
  u32((uint32_t)strlen(kSym));
  u32((uint32_t)strlen(kName));
  u64(7);
  put(kSym, strlen(kSym));
  put(kName, strlen(kName));
  put(kCode, sizeof kCode);
  u32(0); /* add: offset, length, line, samples */
  u32(3);
  u32(3);
  u32(2);
  u32(3); /* cmp */
  u32(3);
  u32(4);
  u32(5);
  __nfcxx_prof_chunk(0xFFFFFFFBu, buf, (uint32_t)n);
  return 0;
}

static int fail(const char *what) {
  fprintf(stderr, "jitchunk: %s\n", what);
  return 1;
}

/* the integer SQL returns (one row, one column), or -1 */
static long long one(sqlite3 *db, const char *sql) {
  sqlite3_stmt *st;
  long long v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return -1;
  if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL) v = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  return v;
}

static int check(const char *path) {
  sqlite3 *db;
  sqlite3_stmt *st;
  int ok = 1;
  if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) return fail("cannot open the database");
#define LAST "(SELECT max(run_id) FROM runs)"
  if (one(db, "SELECT calls FROM sites WHERE run_id = " LAST " AND name = 'nfcast_jit:t.lua:3:for'") != 2) ok = fail("site: name or calls");
  if (one(db, "SELECT jit_samples_total * 100 + jit_samples_in_jit FROM runs WHERE run_id = " LAST) != 1007) ok = fail("run: sample totals");
  if (one(db, "SELECT count(*) FROM jit_regions r JOIN sites s USING (run_id, site) WHERE r.run_id = " LAST
              " AND r.symbol = 'nfcast_jit:t.lua:3:for' AND r.name = 'for loop at t.lua:3 in main chunk' AND r.seq = 1"
              " AND r.freed = 1 AND r.samples = 7") != 1)
    ok = fail("region: fields or join to its site");
  if (sqlite3_prepare_v2(db, "SELECT code FROM jit_regions WHERE run_id = " LAST, -1, &st, NULL) == SQLITE_OK) {
    if (sqlite3_step(st) != SQLITE_ROW || sqlite3_column_bytes(st, 0) != (int)sizeof kCode ||
        memcmp(sqlite3_column_blob(st, 0), kCode, sizeof kCode) != 0)
      ok = fail("region: code bytes");
    sqlite3_finalize(st);
  } else {
    ok = fail("region: no code column");
  }
  if (one(db, "SELECT group_concat(offset || ':' || length || ':' || line || ':' || samples, ' ') = '0:3:3:2 3:3:4:5'"
              " FROM (SELECT * FROM jit_insns WHERE run_id = " LAST " ORDER BY offset)") != 1)
    ok = fail("instructions");
  sqlite3_close(db);
  if (ok) printf("jitchunk: ok (a named JIT site, its samples chunk, region and instructions)\n");
  return ok ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc == 2 && strcmp(argv[1], "write") == 0) return write_profile();
  if (argc == 3 && strcmp(argv[1], "check") == 0) return check(argv[2]);
  fprintf(stderr, "usage: jitchunk write | jitchunk check DB\n");
  return 2;
}
