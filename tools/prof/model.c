/* model: a roofline estimate per site from a profile database (docs/notes/profiler-model.md, "Models", 1).
 *
 *   model DB [RUN]
 *
 * For each site of RUN (default: the latest run) it estimates whether the site is compute- or memory-bound. These are
 * estimates, not measurements of the memory system (no hardware counters exist here). When the run has a --profile-ir file
 * with the byte events (ir_lines, NFCXX_PROFILE_IR_BYTES=1), the rows are its functions:
 *   work     = the instructions of the function's own code
 *   traffic  = the bytes its instructions loaded and stored, the stack's left out
 * and the efficiency is given where a site of the same name (and no second function of that name) has a time. Nothing says
 * which level of memory the bytes came from, so with the cache bandwidths in the machine record attainable and efficiency
 * take L1 (a ceiling), and the bound and data columns say what the other levels would mean. A record without them (from an
 * older probe) takes the DRAM's bandwidth, the pessimistic case, and its efficiency can pass 100%.
 * Without them the rows are the sites, with PROXIES:
 *   work     = self_instructions, the instructions of the site's own code (callgrind, see prof2sql)
 *   traffic  = alloc_bytes, the bytes the site requested from the heap (a stand-in for memory traffic)
 *   peak     = the machine record's peak instruction rate (an older record: the clock x 1 instruction per cycle)
 *   bandwidth = the machine record's streaming memory bandwidth (GB/s)
 * With these, intensity = work / traffic (instructions per byte), balance = peak / bandwidth, and the roofline bound is
 *   attainable = min(peak, bandwidth x intensity)
 * A site is compute-bound when intensity >= balance, memory-bound otherwise. efficiency = achieved / attainable, where
 * achieved = work / exclusive_ns. Sites without self_instructions, or with no machine record, print n/a.
 *
 * The machine record must come from a run with NFCXX_PROFILE_BENCH=1 (the clock, peak rate and bandwidths are measured then).
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>

static int fail(const char *msg) {
  fprintf(stderr, "model: %s\n", msg);
  return 1;
}

/* the first number after "label :" at the start of a line of the machine text, or -1 when absent or zero */
static double machine_value(const char *text, const char *label) {
  size_t n = strlen(label);
  const char *p = text;
  while (p != NULL) {
    if (strncmp(p, label, n) == 0) {
      const char *q = p + n + strspn(p + n, " ");
      if (*q == ':') {
        double v = strtod(q + 1, NULL);
        return v > 0 ? v : -1;
      }
    }
    p = strchr(p, '\n');
    if (p != NULL) p++;
  }
  return -1;
}

/* The roofs of a machine record; a figure the record does not have is negative. */
struct roofs {
  double peak;     /* G instructions per second: measured, or in an old record the clock x 1 IPC */
  int measured;    /* peak is measured */
  double l1, l2;   /* GB/s from the caches, absent from an old record */
  double l3;       /* absent from a record without the L3 line, or when the probe could not measure it */
  double mem;      /* GB/s from memory */
};

static struct roofs machine_roofs(const char *text) {
  struct roofs r;
  double peak = machine_value(text, "peak instr");
  r.measured = peak > 0;
  r.peak = r.measured ? peak : machine_value(text, "clock");
  r.l1 = machine_value(text, "L1 bandwidth");
  r.l2 = machine_value(text, "L2 bandwidth");
  r.l3 = machine_value(text, "L3 bandwidth");
  r.mem = machine_value(text, "mem bandwidth");
  return r;
}

static const char *peak_source(const struct roofs *r) { return r->measured ? "measured" : "clock x 1 IPC"; }

/* the attainable instruction rate at INTENSITY with data from a level of BW GB/s */
static double attainable_at(const struct roofs *r, double bw, double intensity) {
  return bw * intensity < r->peak ? bw * intensity : r->peak;
}

/* The bound of a row when the record has the cache bandwidths. Nothing says where the row's data was, so the name says
 * from which level on it would be memory-bound. TRAFFIC 0 is compute-bound. */
static const char *bound_of(const struct roofs *r, double work, double traffic) {
  if (traffic <= 0 || work / traffic >= r->peak / r->mem) return "compute";
  if (work / traffic < r->peak / r->l1) return "memory";
  if (r->l2 > 0 && work / traffic < r->peak / r->l2) return "mem-if-L2";
  if (r->l3 > 0 && work / traffic < r->peak / r->l3) return "mem-if-L3";
  return "mem-if-DRAM";
}

/* The farthest level whose roof still allows the measured rate (G instr/s): the data was at least that close. */
static const char *level_needed(const struct roofs *r, double work, double traffic, double achieved) {
  if (traffic <= 0) return achieved <= r->peak ? "none" : "over";
  if (achieved <= attainable_at(r, r->mem, work / traffic)) return "DRAM";
  if (r->l3 > 0 && achieved <= attainable_at(r, r->l3, work / traffic)) return "L3";
  if (r->l2 > 0 && achieved <= attainable_at(r, r->l2, work / traffic)) return "L2";
  return achieved <= attainable_at(r, r->l1, work / traffic) ? "L1" : "over";
}

/* The rows of a run that has the bytes: one per function of ir_lines. Returns 0 when printed, 1 on an error, and -1 when
 * the run (or the database) has no bytes, so the sites are the rows. */
static int model_lines(sqlite3 *db, sqlite3_int64 run, const struct roofs *r) {
  sqlite3_stmt *st = NULL;
  int rc, have = 0, roofs = r->peak > 0 && r->mem > 0, caches = roofs && r->l1 > 0;
  long long unsized = 0;
  if (sqlite3_prepare_v2(db, "SELECT 1 FROM ir_lines WHERE run_id = ?1 AND load_bytes IS NOT NULL LIMIT 1;", -1, &st, NULL) !=
      SQLITE_OK)
    return -1; /* a database from before ir_lines */
  sqlite3_bind_int64(st, 1, run);
  have = sqlite3_step(st) == SQLITE_ROW;
  sqlite3_finalize(st);
  if (!have) return -1;
  if (sqlite3_prepare_v2(db,
        "WITH f AS (SELECT object, function, SUM(instructions) AS work, SUM(load_bytes + store_bytes) AS traffic,"
        "                  SUM(unsized) AS unsized FROM ir_lines WHERE run_id = ?1 GROUP BY object, function)"
        " SELECT function, work, traffic, unsized,"
        "   CASE WHEN (SELECT COUNT(*) FROM f AS g WHERE g.function = f.function) = 1"
        "         AND (SELECT COUNT(*) FROM sites WHERE run_id = ?1 AND name = f.function) = 1"
        "        THEN (SELECT exclusive_ns FROM sites WHERE run_id = ?1 AND name = f.function) END"
        " FROM f ORDER BY traffic DESC, work DESC, function, object;", -1, &st, NULL) != SQLITE_OK)
    return fail("prepare");
  sqlite3_bind_int64(st, 1, run);
  printf("run %lld: roofline from --profile-ir (work = instructions, traffic = bytes loaded and stored, stack left out)\n",
         (long long)run);
  if (caches) {
    printf("  peak %.2f G instr/s (%s); GB/s: L1 %.2f", r->peak, peak_source(r), r->l1);
    if (r->l2 > 0) printf(", L2 %.2f", r->l2);
    if (r->l3 > 0) printf(", L3 %.2f", r->l3);
    printf(", DRAM %.2f\n", r->mem);
    printf("  attainable and eff take the data from L1 (a ceiling); \"mem-if-X\": memory-bound if it comes from X or farther\n");
    printf("  data: the farthest level that could still give the measured rate\n");
  } else if (roofs) {
    printf("  peak %.2f G instr/s (%s), DRAM bandwidth %.2f GB/s, balance %.3f instr/byte\n", r->peak, peak_source(r), r->mem,
           r->peak / r->mem);
    printf("  the roof takes every byte to come from DRAM: \"memory\" is the pessimistic case\n");
    printf("  eff can pass 100%%: cached data is faster than DRAM%s\n",
           r->measured ? "" : ", and a core retires more than 1 instruction a cycle");
  } else {
    printf("  no clock or bandwidth in the machine record (add the lines to a profile taken with NFCXX_PROFILE_BENCH=1)\n");
  }
  printf("%-20s %12s %12s %12s %12s %8s %s\n", "function", "work(Ir)", "traffic(B)", "intensity", "attainable", "eff",
         caches ? "bound       data" : "bound");
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    const char *name = (const char *)sqlite3_column_text(st, 0);
    double work = (double)sqlite3_column_int64(st, 1);
    double traffic = (double)sqlite3_column_int64(st, 2);
    double excl_ns = (double)sqlite3_column_int64(st, 4); /* 0 when there is no site */
    char intensity_s[32] = "inf", attainable_s[32] = "n/a", eff_s[32] = "n/a";
    const char *bound = "n/a", *level = "n/a";
    unsized += sqlite3_column_int64(st, 3);
    if (traffic > 0) snprintf(intensity_s, sizeof intensity_s, "%.4f", work / traffic);
    if (roofs) {
      int compute = traffic <= 0 || work / traffic >= r->peak / r->mem;
      double attainable = traffic <= 0 ? r->peak : attainable_at(r, caches ? r->l1 : r->mem, work / traffic);
      snprintf(attainable_s, sizeof attainable_s, "%.2f", attainable);
      bound = caches ? bound_of(r, work, traffic) : compute ? "compute" : "memory";
      if (excl_ns > 0 && attainable > 0) {
        snprintf(eff_s, sizeof eff_s, "%.1f%%", 100.0 * (work / excl_ns) / attainable);
        if (caches) level = level_needed(r, work, traffic, work / excl_ns);
      }
    }
    printf("%-20s %12.0f %12.0f %12s %12s %8s ", name, work, traffic, intensity_s, attainable_s, eff_s);
    if (caches) printf("%-11s %s\n", bound, level);
    else printf("%s\n", bound);
  }
  sqlite3_finalize(st);
  if (unsized > 0) printf("  %lld accesses of unknown size are not in the traffic\n", unsized);
  return rc == SQLITE_DONE ? 0 : fail("read error");
}

int main(int argc, char **argv) {
  sqlite3 *db = NULL;
  sqlite3_stmt *st = NULL;
  sqlite3_int64 run = 0;
  const char *machine = NULL;
  char *machine_copy = NULL;
  struct roofs r;
  double bw_gbs, peak, balance;
  int rc;

  if (argc != 2 && argc != 3) return fail("usage: model DB [RUN]");
  if (sqlite3_open_v2(argv[1], &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) return fail("cannot open the database");
  if (argc == 3) {
    run = (sqlite3_int64)strtoll(argv[2], NULL, 10);
  } else {
    if (sqlite3_prepare_v2(db, "SELECT MAX(run_id) FROM runs;", -1, &st, NULL) != SQLITE_OK) return fail("no runs table");
    if (sqlite3_step(st) == SQLITE_ROW) run = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
  }
  if (run <= 0) return fail("no run");

  if (sqlite3_prepare_v2(db, "SELECT machine FROM runs WHERE run_id = ?1;", -1, &st, NULL) != SQLITE_OK) return fail("prepare");
  sqlite3_bind_int64(st, 1, run);
  if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0) != NULL) {
    machine_copy = strdup((const char *)sqlite3_column_text(st, 0));
    machine = machine_copy;
  }
  sqlite3_finalize(st);
  r = machine_roofs(machine);
  bw_gbs = r.mem;
  rc = model_lines(db, run, &r);
  if (rc >= 0) {
    free(machine_copy);
    sqlite3_close(db);
    return rc;
  }
  if (r.peak < 0 || bw_gbs < 0) {
    printf("run %lld: no clock or bandwidth in the machine record (profile with NFCXX_PROFILE_BENCH=1)\n", (long long)run);
    free(machine_copy);
    sqlite3_close(db);
    return 0;
  }
  peak = r.peak;
  balance = peak / bw_gbs;    /* instructions per byte at which the two roofs meet */

  printf("run %lld: PROXY roofline (work = self instructions, traffic = allocated bytes)\n", (long long)run);
  printf("  peak %.2f G instr/s (%s), DRAM bandwidth %.2f GB/s, balance %.3f instr/byte\n", peak, peak_source(&r), bw_gbs,
         balance);
  printf("%-20s %12s %12s %12s %12s %8s %s\n", "site", "work(Ir)", "traffic(B)", "intensity", "attainable", "eff", "bound");

  if (sqlite3_prepare_v2(db,
        "SELECT name, self_instructions, alloc_bytes, exclusive_ns FROM sites WHERE run_id = ?1 AND name NOT LIKE '(%' "
        "ORDER BY site;", -1, &st, NULL) != SQLITE_OK)
    return fail("prepare");
  sqlite3_bind_int64(st, 1, run);
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    const char *name = (const char *)sqlite3_column_text(st, 0);
    int ir_null = sqlite3_column_type(st, 1) == SQLITE_NULL;
    double work = (double)sqlite3_column_int64(st, 1);
    double traffic = (double)sqlite3_column_int64(st, 2);
    double excl_ns = (double)sqlite3_column_int64(st, 3);
    if (ir_null || excl_ns <= 0) {
      printf("%-20s %12s %12s %12s %12s %8s %s\n", name, ir_null ? "n/a" : "", "", "", "", "", "n/a");
      continue;
    }
    if (traffic <= 0) {
      /* no heap traffic: the site is compute-bound by this model; its attainable rate is the peak */
      double achieved = work / excl_ns;
      printf("%-20s %12.0f %12.0f %12s %12.2f %7.1f%% %s\n", name, work, traffic, "inf", peak, 100.0 * achieved / peak,
             "compute");
      continue;
    } else {
      double intensity = work / traffic;
      double mem_roof = bw_gbs * intensity;
      double attainable = intensity >= balance ? peak : mem_roof;
      double achieved = work / excl_ns;
      printf("%-20s %12.0f %12.0f %12.4f %12.2f %7.1f%% %s\n", name, work, traffic, intensity, attainable,
             100.0 * achieved / attainable, intensity >= balance ? "compute" : "memory");
    }
  }
  sqlite3_finalize(st);
  free(machine_copy);
  sqlite3_close(db);
  return rc == SQLITE_DONE ? 0 : fail("read error");
}
