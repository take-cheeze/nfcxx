/* complexity: growth rates from runs of one program at several input sizes (docs/notes/profiler-model.md, "Growth with
 * the input size").
 *
 *   complexity DB [--top N] [RUN...]
 *
 * The runs are those given, or every run of DB that has a size (prof2sql --size). Two or more runs of one size are averaged,
 * except for the times: what else the machine does only adds to a time, so the least one is taken. Times also count two fits
 * within TIME_NOISE of each other as alike. One run a size is not enough for times, and the output says so.
 * Each quantity is fitted as y = a + b g(n) for g = 1, log n, n, n log n, n^2 and n^3:
 *   per source line and for the whole program (ir_lines, from --profile-ir): instructions, and bytes loaded and stored
 *   per source line of loops in machine code (ir_lines.jit_instructions, a merged nfcast count run): machine instructions.
 *   and of what the C tier compiled (ir_lines.tier_passes, a count run it took part in): loop iterations and function entries.
 *     "instructions" then counts the interpreter's own work only; no two units are added
 *   per site (sites, from --profile): exclusive time and allocated bytes
 * The fit is least squares on the relative error, so that the large sizes do not outweigh the small ones; a is what does not
 * grow (start-up, set-up). The answer is the simplest g whose error is close to the best one's:
 *   "n^2"         the fit
 *   "n|n log n"   the two fit about as well: a wider range of sizes would tell them apart
 *   "none"        no g fits within 10%; see the exponent
 *   "-"           the quantity is zero in every run
 * Lines are told apart by their whole path; the tables show the file's name.
 * "exp" is the exponent between the two largest sizes, log(y2/y1) / log(n2/n1). It is what these inputs did: not a bound,
 * and not the worst case.
 */
#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>

#define MIN_SIZES 4
#define MAX_SIZES 256
#define MODELS 6
#define NOISE 0.002 /* errors below this are exact fits */
#define TIME_NOISE 0.02 /* the same for times: the least of a few runs still varies by about this much */
#define CLOSE 1.5   /* a fit within this factor of the best is about as good */
#define UNFIT 0.10

static const char *const model_names[MODELS] = {"1", "log n", "n", "n log n", "n^2", "n^3"};

static double g(int m, double n) {
  switch (m) {
  case 1: return log2(n);
  case 2: return n;
  case 3: return n * log2(n);
  case 4: return n * n;
  case 5: return n * n * n;
  default: return 0;
  }
}

static double sizes[MAX_SIZES];
static int nsizes;

/* the relative RMS error of the best a + b g(n) for model M, or HUGE_VAL when its b is not positive */
static double fit(int m, const double *y, double floor) {
  double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, a, b = 0, err = 0;
  int i;
  for (i = 0; i < nsizes; i++) {
    double d = y[i] > floor ? y[i] : floor, w = 1 / (d * d), x = g(m, sizes[i]);
    sw += w;
    sx += w * x;
    sy += w * y[i];
    sxx += w * x * x;
    sxy += w * x * y[i];
  }
  if (m != 0) {
    double det = sw * sxx - sx * sx;
    if (det <= 0) return HUGE_VAL;
    b = (sw * sxy - sx * sy) / det;
    if (b <= 0) return HUGE_VAL;
  }
  a = (sy - b * sx) / sw;
  for (i = 0; i < nsizes; i++) {
    double d = y[i] > floor ? y[i] : floor, e = (y[i] - a - b * g(m, sizes[i])) / d;
    err += e * e;
  }
  return sqrt(err / nsizes);
}

/* the verdict on Y into OUT; errors below NOISE_FLOOR are not told apart */
static void classify(const double *y, double noise_floor, char *out, size_t size) {
  double err[MODELS], best = HUGE_VAL, max = 0, limit;
  int i, m, first = -1, second = -1;
  for (i = 0; i < nsizes; i++)
    if (y[i] > max) max = y[i];
  if (max <= 0) {
    snprintf(out, size, "-");
    return;
  }
  for (m = 0; m < MODELS; m++) {
    err[m] = fit(m, y, max * 1e-3);
    if (err[m] < best) best = err[m];
  }
  if (best > UNFIT) {
    snprintf(out, size, "none");
    return;
  }
  limit = best * CLOSE > noise_floor ? best * CLOSE : noise_floor;
  for (m = 0; m < MODELS && second < 0; m++) {
    if (err[m] > limit) continue;
    if (first < 0) first = m;
    else if (best > noise_floor) second = m;
  }
  if (second < 0) snprintf(out, size, "%s", model_names[first]);
  else snprintf(out, size, "%s|%s", model_names[first], model_names[second]);
}

static void exponent(const double *y, char *out, size_t size) {
  double y1 = y[nsizes - 2], y2 = y[nsizes - 1];
  if (y1 > 0 && y2 > 0) snprintf(out, size, "%.2f", log(y2 / y1) / log(sizes[nsizes - 1] / sizes[nsizes - 2]));
  else snprintf(out, size, "-");
}

/* a row of a table: a key and two quantities by size */
typedef struct {
  char *key;
  double y[2][MAX_SIZES];
} series;

typedef struct {
  series *v;
  size_t n, cap;
} table;

static series *row(table *t, const char *key) {
  size_t i;
  for (i = 0; i < t->n; i++) /* rows come ordered by key: the last is the likely one */
    if (strcmp(t->v[t->n - 1 - i].key, key) == 0) return &t->v[t->n - 1 - i];
  if (t->n == t->cap) {
    size_t cap = t->cap ? t->cap * 2 : 64;
    series *v = (series *)realloc(t->v, cap * sizeof *v);
    if (v == NULL) exit(2);
    t->v = v;
    t->cap = cap;
  }
  memset(&t->v[t->n], 0, sizeof t->v[t->n]);
  t->v[t->n].key = strdup(key);
  if (t->v[t->n].key == NULL) exit(2);
  return &t->v[t->n++];
}

static int order_by; /* the quantity rows are ordered by, at the largest size */

static int larger_first(const void *a, const void *b) {
  const series *x = (const series *)a, *y = (const series *)b;
  double u = x->y[order_by][nsizes - 1], v = y->y[order_by][nsizes - 1];
  return u < v ? 1 : u > v ? -1 : strcmp(x->key, y->key);
}

/* KEY without the directories of its file ("dir/a.c:3 f" prints as "a.c:3 f"): the slashes before the line number */
static const char *short_key(const char *key) {
  const char *p, *start = key;
  for (p = key; *p != '\0' && *p != ':'; p++)
    if (*p == '/') start = p + 1;
  return *p == ':' ? start : key;
}

/* NOISE0 is the noise floor of the first quantity; the second is always a count */
static void print_table(table *t, const char *what, const char *const names[2], double noise0, size_t top) {
  size_t i;
  int q;
  if (t->n == 0) return;
  qsort(t->v, t->n, sizeof *t->v, larger_first);
  printf("\n%-40s %-14s %5s %14s  %-14s %5s %14s\n", what, names[0], "exp", "at largest n", names[1], "exp", "at largest n");
  for (i = 0; i < t->n && i < top; i++) {
    printf("%-40s", short_key(t->v[i].key));
    for (q = 0; q < 2; q++) {
      char verdict[32], exp[16];
      classify(t->v[i].y[q], q == 0 ? noise0 : NOISE, verdict, sizeof verdict);
      exponent(t->v[i].y[q], exp, sizeof exp);
      printf(" %-14s %5s %14.0f ", verdict, exp, t->v[i].y[q][nsizes - 1]);
    }
    printf("\n");
  }
  if (t->n > top) printf("(%zu more rows: --top)\n", t->n - top);
}

static sqlite3 *db;
static char *run_list; /* the runs, as an SQL list */

static int fail(const char *msg) {
  fprintf(stderr, "complexity: %s\n", msg);
  return 1;
}

static sqlite3_stmt *query(const char *fmt) {
  sqlite3_stmt *st = NULL;
  char *sql = sqlite3_mprintf(fmt, run_list);
  if (sql == NULL || sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) {
    fprintf(stderr, "complexity: %s\n", sqlite3_errmsg(db));
    exit(1);
  }
  sqlite3_free(sql);
  return st;
}

static int size_index(double n) {
  int i;
  for (i = 0; i < nsizes; i++)
    if (sizes[i] == n) return i;
  return -1;
}

/* Fills T from the rows (key, size, quantity 0, quantity 1) of a query: each is the sum over one size's runs that have
 * the table, and COUNTS says how many those are, so the value is their mean (a key missing from a run counts as zero).
 * With LEAST, quantity 0 is already the least of those runs' values and is taken as it is. */
static void collect(table *t, sqlite3_stmt *st, const double *counts, int least) {
  int rc;
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    const char *key = (const char *)sqlite3_column_text(st, 0);
    int i = size_index(sqlite3_column_double(st, 1)), q;
    series *s;
    if (i < 0 || key == NULL) continue;
    s = row(t, key);
    for (q = 0; q < 2; q++) s->y[q][i] = sqlite3_column_double(st, 2 + q) / (least && q == 0 ? 1 : counts[i]);
  }
  if (rc != SQLITE_DONE) exit(fail("read error"));
  sqlite3_finalize(st);
}

/* the sizes of the runs that have rows in FROM (ir_lines or sites), ascending, and the number of such runs of each */
static void read_sizes(const char *from, double *counts) {
  char fmt[256];
  sqlite3_stmt *st;
  snprintf(fmt, sizeof fmt,
           "SELECT input_size, COUNT(*) FROM runs WHERE run_id IN (%%s) AND run_id IN (SELECT run_id FROM %s)"
           " GROUP BY input_size ORDER BY input_size;", from);
  st = query(fmt);
  for (nsizes = 0; nsizes < MAX_SIZES && sqlite3_step(st) == SQLITE_ROW; nsizes++) {
    sizes[nsizes] = sqlite3_column_double(st, 0);
    counts[nsizes] = sqlite3_column_double(st, 1);
  }
  sqlite3_finalize(st);
}

/* what nfcast ran as native code, in a unit and a column of ir_lines of its own */
typedef struct {
  const char *column, *what, *title, *unit;
} native_unit;
static const native_unit native_units[2] = {
    {"jit_instructions", "machine code (nfcast's JIT)", "line, in machine code", "machine instr"},
    {"tier_passes", "compiled code (nfcast's C tier)", "line, in compiled code (loop iterations, function entries)", "passes"},
};

/* whether a run fitted here has lines with that unit (the column is missing from a database of an older layout) */
static int has_native(const native_unit *u) {
  sqlite3_stmt *st = NULL;
  int have = 0;
  char *sql = sqlite3_mprintf("SELECT 1 FROM ir_lines WHERE run_id IN (%s) AND %s > 0 LIMIT 1;", run_list, u->column);
  if (sql != NULL && sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) have = sqlite3_step(st) == SQLITE_ROW;
  sqlite3_finalize(st);
  sqlite3_free(sql);
  return have;
}

/* the fits per line of the unit U, with the line's bytes (all of them, whatever ran it) */
static void fit_native(const native_unit *u, const double *counts, int bytes, size_t top) {
  const char *names[2] = {u->unit, "bytes"};
  table t = {0};
  char sql[512];
  snprintf(sql, sizeof sql,
           "SELECT l.file || ':' || l.line || ' ' || l.function AS k, r.input_size, SUM(l.%s), %s"
           " FROM ir_lines l JOIN runs r USING (run_id)"
           " WHERE l.run_id IN (%%s) AND l.%s > 0 GROUP BY k, r.input_size ORDER BY k;",
           u->column, bytes ? "SUM(l.load_bytes + l.store_bytes)" : "0", u->column);
  collect(&t, query(sql), counts, 0);
  order_by = 0;
  print_table(&t, u->title, names, NOISE, top);
}

static int enough(const char *what) {
  if (nsizes == 0) return 0;
  if (nsizes < MIN_SIZES) {
    printf("\n%s: %d sizes, at least %d are needed\n", what, nsizes, MIN_SIZES);
    return 0;
  }
  printf("\n%s: %d sizes from %.0f to %.0f", what, nsizes, sizes[0], sizes[nsizes - 1]);
  if (sizes[nsizes - 1] < 8 * sizes[0]) printf(" (a narrow range: under 8x, the verdicts are weak)");
  printf("\n");
  return 1;
}

int main(int argc, char **argv) {
  static const char *const line_names[2] = {"instructions", "bytes"};
  static const char *const site_names[2] = {"time (ns)", "alloc bytes"};
  table total = {0}, lines = {0}, sites = {0};
  double counts[MAX_SIZES];
  size_t top = 20, len = 0;
  int i, found = 0, bytes, native[2] = {0, 0};
  sqlite3_stmt *st;

  if (argc < 2) return fail("usage: complexity DB [--top N] [RUN...]");
  run_list = (char *)calloc((size_t)argc + 1, 24);
  if (run_list == NULL) return 2;
  for (i = 2; i < argc; i++) {
    char *end;
    long long v;
    if (strcmp(argv[i], "--top") == 0 && i + 1 < argc) {
      top = (size_t)strtoull(argv[++i], NULL, 10);
      continue;
    }
    v = strtoll(argv[i], &end, 10);
    if (*end != '\0' || v <= 0) return fail("a run is a positive number");
    len += (size_t)sprintf(run_list + len, "%s%lld", len ? "," : "", v);
  }
  if (sqlite3_open_v2(argv[1], &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) return fail("cannot open the database");
  if (len == 0) {
    free(run_list);
    run_list = strdup("SELECT run_id FROM runs");
  }
  /* only runs with a usable size */
  {
    char *all = sqlite3_mprintf("SELECT run_id FROM runs WHERE run_id IN (%s) AND input_size > 1", run_list);
    if (all == NULL) return 2;
    free(run_list);
    run_list = strdup(all);
    sqlite3_free(all);
  }
  if (sqlite3_prepare_v2(db, "SELECT input_size, run_id FROM runs;", -1, &st, NULL) != SQLITE_OK)
    return fail("no run sizes in this database (import with prof2sql --size)");
  sqlite3_finalize(st);

  read_sizes("ir_lines", counts);
  if (enough("by line (--profile-ir or nfcast counts)")) {
    found = 1;
    st = query("SELECT COUNT(*) FROM ir_lines WHERE run_id IN (%s) AND load_bytes IS NULL;");
    bytes = sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int64(st, 0) == 0;
    sqlite3_finalize(st);
    if (!bytes) printf("  some runs lack the byte events (NFCXX_PROFILE_IR_BYTES=1): bytes are not fitted\n");
    st = query(bytes ? "SELECT 'whole program', r.input_size, SUM(l.instructions), SUM(l.load_bytes + l.store_bytes)"
                       " FROM ir_lines l JOIN runs r USING (run_id) WHERE l.run_id IN (%s) GROUP BY r.input_size;"
                     : "SELECT 'whole program', r.input_size, SUM(l.instructions), 0"
                       " FROM ir_lines l JOIN runs r USING (run_id) WHERE l.run_id IN (%s) GROUP BY r.input_size;");
    collect(&total, st, counts, 0);
    st = query(bytes ? "SELECT l.file || ':' || l.line || ' ' || l.function AS k, r.input_size, SUM(l.instructions),"
                       " SUM(l.load_bytes + l.store_bytes) FROM ir_lines l JOIN runs r USING (run_id)"
                       " WHERE l.run_id IN (%s) GROUP BY k, r.input_size ORDER BY k;"
                     : "SELECT l.file || ':' || l.line || ' ' || l.function AS k, r.input_size, SUM(l.instructions), 0"
                       " FROM ir_lines l JOIN runs r USING (run_id) WHERE l.run_id IN (%s) GROUP BY k, r.input_size ORDER BY k;");
    collect(&lines, st, counts, 0);
    order_by = 0;
    for (i = 0; i < 2; i++)
      if ((native[i] = has_native(&native_units[i])))
        printf("  some lines ran in %s: \"instructions\" counts the interpreter's part only\n", native_units[i].what);
    print_table(&total, "", line_names, NOISE, 1);
    print_table(&lines, "line", line_names, NOISE, top);
    if (bytes) { /* a line can move far more than its instructions show: a bulk copy */
      order_by = 1;
      print_table(&lines, "line, by bytes", line_names, NOISE, top);
    }
    for (i = 0; i < 2; i++)
      if (native[i]) fit_native(&native_units[i], counts, bytes, top);
  }
  read_sizes("sites", counts);
  if (enough("--profile")) {
    found = 1;
    for (i = 0; i < nsizes && counts[i] >= 2; i++) {}
    if (i < nsizes) printf("  one run at some sizes: the times are unreliable; repeat each size (the least time is taken)\n");
    /* a run's rows of one name are summed first (two objects may each have a static function of that name) */
    st = query("SELECT k, input_size, MIN(ns), SUM(bytes) FROM (SELECT s.name AS k, r.input_size AS input_size,"
               " SUM(s.exclusive_ns) AS ns, SUM(s.alloc_bytes) AS bytes FROM sites s JOIN runs r USING (run_id)"
               " WHERE s.run_id IN (%s) GROUP BY k, s.run_id) GROUP BY k, input_size ORDER BY k;");
    collect(&sites, st, counts, 1);
    order_by = 0;
    print_table(&sites, "site", site_names, TIME_NOISE, top);
  }
  sqlite3_close(db);
  free(run_list);
  if (!found) return fail("nothing to fit: import runs of at least 4 sizes with prof2sql --size");
  return 0;
}
