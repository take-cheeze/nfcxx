/* prof2sql: imports a profile written by lib/prof (format version 1) into a SQLite database.
 *
 *   prof2sql PROFILE DB [CALLGRIND_OUT]
 *   prof2sql LINES DB                    a callgrind-format file by line (--profile-ir's) as a run of its own
 *   prof2sql PROFILE DB LINES            the same file, its lines added to the profile's run
 * Each form takes --size N as well: the size of the run's input, kept in runs.input_size for tools/prof/complexity.c.
 *
 * Each import adds one row to `runs` and one row per site to `sites`. The per-site figures come from walking each thread's
 * calls: calls is the number of enters, inclusive_ns the time between an enter and its exit, and exclusive_ns the same time
 * less the time of the calls made inside it (self time). A call still open when the profile ends (a thread still running at
 * exit) is counted in runs.open_calls and left out of the sites.
 *
 * The allocation counts of each thread (chunk tid 0xFFFFFFFC, docs/notes/profile-format.md) are added to the sites: allocs,
 * alloc_bytes and frees of the site. The sites 0xFFFFFFFF (outside: no open call) and 0xFFFFFFFE (overflow) are stored as
 * the rows "(outside)" and "(overflow)" with calls 0.
 *
 * With CALLGRIND_OUT (a file from `valgrind --tool=callgrind --dump-instr=yes`), each site also gets self_instructions: the
 * Ir (instructions executed) of its function, without the instructions of the functions it calls. That is the compute
 * count of a C site (docs/notes/profiler.md, "Compute counts"). See cg_* below for how a site is matched to a callgrind
 * function, and tests/prof/callgrind.sh for the cross-check. Without it the column is NULL.
 *
 * LINES is a callgrind-format file with `positions: line`, as --profile-ir writes it (docs/notes/profile-ir.md). Its self
 * costs go to ir_lines, one row per object, file, function and line: Ir, and the bytes loaded and stored when the file has
 * the events Dlb Dsb Slb Ssb Du (NFCXX_PROFILE_IR_BYTES=1; NULL without them). Call lines carry inclusive estimates and are
 * not stored. A merged nfcast count run (docs/notes/ast.md, "Counts per line") has the event Mi as well, the machine
 * instructions of the JIT's loops: it goes to jit_instructions (NULL without it), and is never added to instructions. One in which
 * the C tier took part has Ci, the passes of its compiled code (loop iterations and function entries): tier_passes, likewise.
 *
 * The nfcast JIT's instruction samples (chunk tid 0xFFFFFFFB, docs/notes/profile-format.md, "JIT instruction samples") go to
 * jit_regions, one row per compiled loop, and jit_insns, one row per instruction of it. A region's site is the site of its runs
 * in `sites` (the same hash of the loop's symbol), so the two join on (run_id, site).
 *
 * Schema (docs/notes/profiler-model.md):
 *   runs(run_id, source, imported_at, format_version, events, threads, open_calls, machine, allocs, alloc_bytes, frees,
 *        jit_samples_total, jit_samples_in_jit, input_size)
 *   sites(run_id, site, name, calls, inclusive_ns, exclusive_ns, self_instructions, allocs, alloc_bytes, frees),
 *   primary key (run_id, site)
 *   jit_regions(run_id, region, site, symbol, name, seq, freed, samples, code), primary key (run_id, region)
 *   jit_insns(run_id, region, offset, length, line, samples), primary key (run_id, region, offset)
 *   ir_lines(run_id, object, file, function, line, instructions, load_bytes, store_bytes, stack_load_bytes,
 *            stack_store_bytes, unsized, jit_instructions, tier_passes), primary key (run_id, object, file, function, line)
 *
 * The schema version is PRAGMA user_version (SCHEMA_VERSION below). Opening a database runs migrate(): the tables are created
 * if missing, and each column the current schema has but the database lacks is added with ALTER TABLE ... ADD COLUMN. Rows
 * already there are kept; the added allocation counts are 0 and machine and self_instructions are NULL. A database whose
 * version is newer than this program's is refused.
 */
#define _POSIX_C_SOURCE 200809L /* getline, strdup */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>

#define MAX_DEPTH 65536
#define ALLOC_ROW_BYTES 28
#define SITE_OUTSIDE 0xFFFFFFFFu
#define SITE_OVERFLOW 0xFFFFFFFEu

typedef struct {
  uint32_t site;
  uint32_t kind;
  uint64_t ts_ns;
} rec;

typedef struct {
  uint32_t tid;
  uint32_t count;
} chunk;

typedef struct {
  uint32_t site;
  uint64_t enter_ts;
  uint64_t child_ns;
} frame;

typedef struct {
  uint32_t tid;
  frame *stack;
  size_t depth;
  size_t cap;
} thread_state;

typedef struct {
  uint32_t site;
  uint64_t calls;
  uint64_t inclusive_ns;
  uint64_t exclusive_ns;
  uint64_t allocs, alloc_bytes, frees;
  char *name;
  int used;
  int has_self; /* self_instructions is known (a callgrind function matched the site) */
  uint64_t self_ir;
} site_stat;

typedef struct {
  site_stat *slots;
  size_t cap;
  size_t count;
} site_table;

typedef struct {
  thread_state *threads;
  size_t nthreads, capthreads;
  site_table sites;
  uint64_t events;
  uint64_t open_calls;
  char *machine; /* the machine description of the run (the text nfcxx_machine_format wrote), or NULL */
  uint64_t allocs, alloc_bytes, frees; /* the run's allocation totals (0 when the program was not wrapped) */
  unsigned char *jit;                  /* the JIT samples chunk (tid 0xFFFFFFFB) as written, or NULL; parsed by store_jit */
  uint32_t jit_len;
} importer;

static int die(const char *msg) {
  fprintf(stderr, "prof2sql: %s\n", msg);
  return 1;
}

static size_t start_of(uint32_t site, size_t cap) { return (size_t)((site * 2654435761u) & (uint32_t)(cap - 1)); }

static void table_grow(site_table *t) {
  size_t ncap = t->cap ? t->cap * 2 : 256, i;
  site_stat *ns = (site_stat *)calloc(ncap, sizeof(site_stat));
  if (ns == NULL) return;
  for (i = 0; i < t->cap; i++) {
    size_t j;
    if (!t->slots[i].used) continue;
    j = start_of(t->slots[i].site, ncap);
    while (ns[j].used) j = (j + 1) & (ncap - 1);
    ns[j] = t->slots[i];
  }
  free(t->slots);
  t->slots = ns;
  t->cap = ncap;
}

static site_stat *site_of(site_table *t, uint32_t site) {
  size_t j;
  if (t->cap == 0 || (t->count + 1) * 2 > t->cap) table_grow(t);
  if (t->cap == 0) return NULL;
  j = start_of(site, t->cap);
  while (t->slots[j].used) {
    if (t->slots[j].site == site) return &t->slots[j];
    j = (j + 1) & (t->cap - 1);
  }
  t->slots[j].used = 1;
  t->slots[j].site = site;
  t->count++;
  return &t->slots[j];
}

static thread_state *thread_of(importer *im, uint32_t tid) {
  size_t i;
  for (i = 0; i < im->nthreads; i++)
    if (im->threads[i].tid == tid) return &im->threads[i];
  if (im->nthreads == im->capthreads) {
    size_t ncap = im->capthreads ? im->capthreads * 2 : 8;
    thread_state *nt = (thread_state *)realloc(im->threads, ncap * sizeof(thread_state));
    if (nt == NULL) return NULL;
    im->threads = nt;
    im->capthreads = ncap;
  }
  im->threads[im->nthreads].tid = tid;
  im->threads[im->nthreads].stack = NULL;
  im->threads[im->nthreads].depth = 0;
  im->threads[im->nthreads].cap = 0;
  return &im->threads[im->nthreads++];
}

/* one event of a thread: an enter pushes a frame, an exit pops it and credits the site */
static int event(importer *im, uint32_t tid, const rec *r) {
  thread_state *t = thread_of(im, tid);
  site_stat *s;
  if (t == NULL) return die("out of memory");
  if (r->kind == 0) {
    if (t->depth == t->cap) {
      size_t ncap = t->cap ? t->cap * 2 : 64;
      frame *nf;
      if (ncap > MAX_DEPTH) return die("call depth too large");
      nf = (frame *)realloc(t->stack, ncap * sizeof(frame));
      if (nf == NULL) return die("out of memory");
      t->stack = nf;
      t->cap = ncap;
    }
    t->stack[t->depth].site = r->site;
    t->stack[t->depth].enter_ts = r->ts_ns;
    t->stack[t->depth].child_ns = 0;
    t->depth++;
    return 0;
  }
  if (t->depth == 0) return die("exit without an enter");
  {
    frame *f = &t->stack[t->depth - 1];
    uint64_t dur;
    if (f->site != r->site) return die("exit does not match the open enter");
    dur = r->ts_ns >= f->enter_ts ? r->ts_ns - f->enter_ts : 0;
    s = site_of(&im->sites, r->site);
    if (s == NULL) return die("out of memory");
    s->calls++;
    s->inclusive_ns += dur;
    s->exclusive_ns += dur >= f->child_ns ? dur - f->child_ns : 0;
    t->depth--;
    if (t->depth > 0) t->stack[t->depth - 1].child_ns += dur;
  }
  return 0;
}

static int read_profile(FILE *f, importer *im, uint32_t *version) {
  char magic[8];
  uint32_t order;
  uint32_t i;
  chunk ch;
  rec *buf;
  size_t cap_names = 0, nnames = 0;
  struct {
    uint32_t site;
    char *name;
  } *names = NULL;
  if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "NFCPROF1", 8) != 0) return die("not a profile (bad magic)");
  if (fread(version, sizeof *version, 1, f) != 1 || *version != 1) return die("unsupported profile version");
  if (fread(&order, sizeof order, 1, f) != 1 || order != 0x01020304u) return die("profile from another byte order");
  buf = (rec *)malloc(sizeof(rec) * 4096);
  if (buf == NULL) return die("out of memory");
  while (fread(&ch, sizeof ch, 1, f) == 1) {
    if (ch.tid == 0) {
      /* the string table: count entries of { site, len, name } */
      for (i = 0; i < ch.count; i++) {
        uint32_t hdr[2];
        char *name;
        if (fread(hdr, sizeof hdr[0], 2, f) != 2) return die("truncated string table");
        name = (char *)malloc(hdr[1] + 1);
        if (name == NULL) return die("out of memory");
        if (fread(name, 1, hdr[1], f) != hdr[1]) return die("truncated string table");
        name[hdr[1]] = '\0';
        if (nnames == cap_names) {
          size_t ncap = cap_names ? cap_names * 2 : 256;
          void *nn = realloc(names, ncap * sizeof *names);
          if (nn == NULL) return die("out of memory");
          names = nn;
          cap_names = ncap;
        }
        names[nnames].site = hdr[0];
        names[nnames].name = name;
        nnames++;
      }
      continue;
    }
    if (ch.tid == 0xFFFFFFFCu) {
      /* one thread's allocation counts by site: count bytes, ALLOC_ROW_BYTES per row (site, allocs, bytes, frees) */
      uint32_t r;
      if (ch.count % ALLOC_ROW_BYTES != 0) return die("bad allocation chunk size");
      for (r = 0; r < ch.count / ALLOC_ROW_BYTES; r++) {
        unsigned char row[ALLOC_ROW_BYTES];
        uint32_t site;
        uint64_t allocs, bytes, frees;
        site_stat *s;
        if (fread(row, 1, sizeof row, f) != sizeof row) return die("truncated allocation chunk");
        memcpy(&site, row, 4);
        memcpy(&allocs, row + 4, 8);
        memcpy(&bytes, row + 12, 8);
        memcpy(&frees, row + 20, 8);
        s = site_of(&im->sites, site);
        if (s == NULL) return die("out of memory");
        s->allocs += allocs;
        s->alloc_bytes += bytes;
        s->frees += frees;
      }
      continue;
    }
    if (ch.tid == 0xFFFFFFFBu) {
      /* the nfcast JIT's instruction samples: count bytes, kept whole (a run writes one; a second replaces the first) */
      unsigned char *b = (unsigned char *)malloc(ch.count ? ch.count : 1u);
      if (b == NULL) return die("out of memory");
      if (fread(b, 1, ch.count, f) != ch.count) {
        free(b);
        return die("truncated JIT samples chunk");
      }
      free(im->jit);
      im->jit = b;
      im->jit_len = ch.count;
      continue;
    }
    if (ch.tid == 0xFFFFFFFEu || ch.tid == 0xFFFFFFFDu) {
      /* the machine description (0xFFFFFFFE) or the allocation counters (0xFFFFFFFD): count bytes of text */
      char *text = (char *)malloc(ch.count + 1u);
      if (text == NULL) return die("out of memory");
      if (fread(text, 1, ch.count, f) != ch.count) return die("truncated machine description");
      text[ch.count] = '\0';
      if (ch.tid == 0xFFFFFFFDu) {
        unsigned long long a = 0, b = 0, fr = 0;
        if (sscanf(text, "allocs=%llu alloc_bytes=%llu frees=%llu", &a, &b, &fr) == 3) {
          im->allocs = a;
          im->alloc_bytes = b;
          im->frees = fr;
        }
        free(text);
      } else {
        free(im->machine);
        im->machine = text;
      }
      continue;
    }
    if (ch.count == 0 || ch.count > 4096) return die("bad chunk size");
    if (fread(buf, sizeof(rec), ch.count, f) != ch.count) return die("truncated chunk");
    for (i = 0; i < ch.count; i++) {
      if (buf[i].kind > 1) return die("bad event kind");
      if (event(im, ch.tid, &buf[i]) != 0) return 1;
      im->events++;
    }
  }
  if (!feof(f)) return die("read error");
  free(buf);
  /* names: the string table comes last in the file, so they are attached after the events */
  {
    size_t k;
    for (k = 0; k < nnames; k++) {
      site_stat *s = NULL;
      size_t j;
      if (im->sites.cap == 0) continue;
      j = start_of(names[k].site, im->sites.cap);
      while (im->sites.slots[j].used) {
        if (im->sites.slots[j].site == names[k].site) {
          s = &im->sites.slots[j];
          break;
        }
        j = (j + 1) & (im->sites.cap - 1);
      }
      if (s != NULL) {
        free(s->name);
        s->name = names[k].name;
        names[k].name = NULL;
      }
    }
    for (k = 0; k < nnames; k++) free(names[k].name);
    free(names);
  }
  {
    size_t t;
    for (t = 0; t < im->nthreads; t++) im->open_calls += im->threads[t].depth;
  }
  return 0;
}

/* ---- callgrind: the self instructions of each site (optional third argument) ----
 *
 * The file must come from `valgrind --tool=callgrind --dump-instr=yes` (positions: instr line, events: Ir). Each function
 * of the file is keyed by its name without callgrind's recursion suffix, so fib and fib'2 (the recursive levels) are one
 * function. For each function we keep:
 *   self:  the sum of the Ir of its cost lines, leaving out the call lines (the cost on a call line is the callee's
 *          inclusive cost, not this function's own);
 *   entry: the target address of the first call to it, which is its first instruction. Callgrind writes addresses as
 *          link-time addresses of the object, so the entry is comparable with a site's offset up to a constant base.
 * A site named by its symbol matches the function of that name. A site named +0x<offset> is a static function (no
 * dynamic symbol); it matches the function whose entry is base + offset, where base is found from a site with a symbol
 * name: base = entry(that function) - site(that site). Where there is no such site, the +0x sites are left NULL.
 */
typedef struct {
  char *name;
  uint64_t self;
  uint64_t entry;
  int has_entry;
} cg_fn;

typedef struct {
  cg_fn *slots; /* open addressing by name; a slot is used when name is not NULL */
  size_t cap, count;
  char **ids;   /* callgrind's name compression: ids[k] is the function key of the name with id k, or NULL */
  size_t nids;
} cg_table;

static uint64_t hash_name(const char *s) {
  uint64_t h = 1469598103934665603u;
  while (*s) {
    h ^= (unsigned char)*s++;
    h *= 1099511628211u;
  }
  return h;
}

static void cg_grow(cg_table *t) {
  size_t ncap = t->cap ? t->cap * 2 : 1024, i;
  cg_fn *ns = (cg_fn *)calloc(ncap, sizeof(cg_fn));
  if (ns == NULL) return; /* keep the old table; cg_lookup then refuses new names */
  for (i = 0; i < t->cap; i++) {
    size_t j;
    if (t->slots[i].name == NULL) continue;
    j = hash_name(t->slots[i].name) & (ncap - 1);
    while (ns[j].name != NULL) j = (j + 1) & (ncap - 1);
    ns[j] = t->slots[i];
  }
  free(t->slots);
  t->slots = ns;
  t->cap = ncap;
}

/* the function of NAME; with CREATE, a new one when there is none (NULL if the table cannot grow) */
static cg_fn *cg_lookup(cg_table *t, const char *name, int create) {
  size_t j;
  if (create && (t->cap == 0 || (t->count + 1) * 2 > t->cap)) cg_grow(t);
  if (t->cap == 0) return NULL;
  j = hash_name(name) & (t->cap - 1);
  while (t->slots[j].name != NULL) {
    if (strcmp(t->slots[j].name, name) == 0) return &t->slots[j];
    j = (j + 1) & (t->cap - 1);
  }
  if (!create || (t->count + 1) * 2 > t->cap) return NULL;
  t->slots[j].name = strdup(name);
  if (t->slots[j].name == NULL) return NULL;
  t->count++;
  return &t->slots[j];
}

/* the function whose entry is ADDR, or NULL */
static cg_fn *cg_by_entry(cg_table *t, uint64_t addr) {
  size_t i;
  for (i = 0; i < t->cap; i++)
    if (t->slots[i].name != NULL && t->slots[i].has_entry && t->slots[i].entry == addr) return &t->slots[i];
  return NULL;
}

/* the function key of a name: the name without a trailing recursion suffix "'<digits>" (callgrind's fib'2) */
static char *cg_key(const char *name) {
  size_t n = strlen(name), i = n;
  char *k;
  while (i > 0 && name[i - 1] >= '0' && name[i - 1] <= '9') i--;
  if (i > 1 && i < n && name[i - 1] == '\'') n = i - 1;
  k = (char *)malloc(n + 1);
  if (k == NULL) return NULL;
  memcpy(k, name, n);
  k[n] = '\0';
  return k;
}

/* a name field of callgrind: "(id) name" defines the id, "(id)" refers to it. Returns the key, or NULL on a bad name. */
static const char *cg_name_ref(cg_table *t, const char *s) {
  char *end;
  unsigned long id;
  const char *name;
  if (*s != '(') return NULL;
  id = strtoul(s + 1, &end, 10);
  if (*end != ')') return NULL;
  name = end + 1;
  while (*name == ' ') name++;
  if (*name != '\0') {
    char *k;
    if (id >= t->nids) {
      size_t nn = (size_t)id + 1024, i;
      char **nids = (char **)realloc(t->ids, nn * sizeof(char *));
      if (nids == NULL) return NULL;
      for (i = t->nids; i < nn; i++) nids[i] = NULL;
      t->ids = nids;
      t->nids = nn;
    }
    k = cg_key(name);
    if (k == NULL) return NULL;
    free(t->ids[id]);
    t->ids[id] = k;
  }
  if (id >= t->nids) return NULL;
  return t->ids[id];
}

/* the address of a position field: "0x..." is absolute, "+n" and "-n" are relative to LAST, "*" is LAST */
static uint64_t cg_pos(const char *tok, uint64_t last) {
  if (tok[0] == '*') return last;
  if (tok[0] == '+' || tok[0] == '-') return (uint64_t)((int64_t)last + strtoll(tok, NULL, 10));
  if (tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) return strtoull(tok, NULL, 16);
  return strtoull(tok, NULL, 10);
}

static int read_callgrind(FILE *f, cg_table *t) {
  char *line = NULL;
  size_t cap = 0;
  ssize_t n;
  cg_fn *cur = NULL, *callee = NULL;
  uint64_t ipos = 0, lpos = 0;
  int skip = 0; /* the next cost line is the cost of a call, not self */
  int saw_positions = 0;
  while ((n = getline(&line, &cap, f)) != -1) {
    char *s = line;
    if (n > 0 && s[n - 1] == '\n') s[n - 1] = '\0';
    if (strncmp(s, "positions:", 10) == 0) {
      const char *want = " instr line";
      if (strcmp(s + 10, want) != 0) {
        free(line);
        return die("callgrind output needs --dump-instr=yes (positions: instr line)");
      }
      saw_positions = 1;
    } else if (strncmp(s, "events:", 7) == 0) {
      if (strncmp(s + 7, " Ir", 3) != 0 || (s[10] != '\0' && s[10] != ' ')) {
        free(line);
        return die("callgrind output must count Ir first");
      }
    } else if (strncmp(s, "fn=", 3) == 0) {
      const char *key = cg_name_ref(t, s + 3);
      cur = key ? cg_lookup(t, key, 1) : NULL;
      if (key == NULL || cur == NULL) {
        free(line);
        return die("cannot read a function name in the callgrind output");
      }
    } else if (strncmp(s, "cfn=", 4) == 0) {
      const char *key = cg_name_ref(t, s + 4);
      callee = key ? cg_lookup(t, key, 1) : NULL;
      if (key == NULL || callee == NULL) {
        free(line);
        return die("cannot read a called function name in the callgrind output");
      }
    } else if (strncmp(s, "calls=", 6) == 0) {
      char a[64], b[64];
      uint64_t target;
      if (sscanf(s + 6, "%*u %63s %63s", a, b) != 2) {
        free(line);
        return die("bad calls line in the callgrind output");
      }
      /* A relative target is relative to the last position of a cost line, and the target does not become the last position:
       * the cost line after a call is the call's own position, relative to the one before it. (Taking the target as the last
       * position put the entry of a recursive callee, written relative after an absolute call to another function, at a wrong
       * address: fib's `calls=1 -38` after `calls=1 0x3ac0` to __cyg_profile_func_enter.) */
      target = cg_pos(a, ipos);
      (void)b; /* the target's line: not needed */
      if (callee != NULL && !callee->has_entry) {
        callee->entry = target;
        callee->has_entry = 1;
      }
      skip = 1;
    } else if (s[0] == '*' || s[0] == '+' || s[0] == '-' || (s[0] >= '0' && s[0] <= '9')) {
      char a[64], b[64];
      unsigned long long cost;
      if (sscanf(s, "%63s %63s %llu", a, b, &cost) != 3) {
        free(line);
        return die("bad cost line in the callgrind output");
      }
      ipos = cg_pos(a, ipos);
      lpos = cg_pos(b, lpos);
      if (skip) {
        skip = 0;
      } else if (cur != NULL) {
        cur->self += cost;
      }
    }
    /* other lines (fl=, fi=, fe=, ob=, cob=, cfi=, summary:, totals:, ...) do not change the counts */
  }
  free(line);
  if (ferror(f)) return die("read error in the callgrind output");
  if (!saw_positions) return die("not a callgrind output file (no positions line)");
  return 0;
}

/* sets has_self and self_ir of each site it can match. A symbol-named site matches by name; a +0x<offset> site matches
 * by entry through the base of the first symbol-named site that has an entry in callgrind. */
static void map_callgrind(importer *im, cg_table *t) {
  uint64_t base = 0;
  int have_base = 0;
  size_t i;
  for (i = 0; i < im->sites.cap; i++) {
    const site_stat *s = &im->sites.slots[i];
    cg_fn *f;
    if (!s->used || s->name == NULL || strncmp(s->name, "+0x", 3) == 0) continue;
    f = cg_lookup(t, s->name, 0);
    if (f == NULL || !f->has_entry) continue;
    if (!have_base) {
      base = f->entry - s->site;
      have_base = 1;
    } else if (base != f->entry - s->site) {
      fprintf(stderr, "prof2sql: warning: %s disagrees with the other symbols about the base address\n", s->name);
    }
  }
  for (i = 0; i < im->sites.cap; i++) {
    site_stat *s = &im->sites.slots[i];
    cg_fn *f = NULL;
    if (!s->used) continue;
    if (s->name == NULL) continue;
    if (strncmp(s->name, "+0x", 3) == 0) {
      if (have_base) f = cg_by_entry(t, base + strtoull(s->name + 3, NULL, 16));
    } else {
      f = cg_lookup(t, s->name, 0);
    }
    if (f == NULL) {
      fprintf(stderr, "prof2sql: warning: no callgrind function for site %s; its self_instructions is NULL\n", s->name);
      continue;
    }
    s->has_self = 1;
    s->self_ir = f->self;
  }
}

static void free_callgrind(cg_table *t) {
  size_t i;
  for (i = 0; i < t->cap; i++) free(t->slots[i].name);
  free(t->slots);
  for (i = 0; i < t->nids; i++) free(t->ids[i]);
  free(t->ids);
}

static int exec(sqlite3 *db, const char *sql) {
  char *err = NULL;
  if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
    fprintf(stderr, "prof2sql: %s\n", err ? err : "sqlite error");
    sqlite3_free(err);
    return 1;
  }
  return 0;
}

/* ---- schema and migration ----
 * SCHEMA_VERSION is the layout this program writes, kept in PRAGMA user_version. Version 0 is a database that never had a
 * version: the first layout (runs without machine and the allocation totals, sites without self_instructions and the
 * allocation counts) or an empty file. Each later layout is a migration step; for now there is one, which adds the columns
 * of version 1 to version 2. migrate() is column-driven: it adds whichever column of added_columns the table lacks, so a
 * database of any earlier layout reaches the current one.
 */
/* 3: jit_regions, jit_insns and the runs.jit_samples_* columns; 4: ir_lines; 5: runs.input_size; 6: ir_lines.jit_instructions;
   7: ir_lines.tier_passes */
#define SCHEMA_VERSION 7

typedef struct {
  const char *table;
  const char *column;
  const char *decl; /* the column's type and constraints; NOT NULL columns carry DEFAULT 0 so existing rows stay valid */
} column_spec;

static const column_spec added_columns[] = {
    {"runs", "machine", "TEXT"},
    {"runs", "allocs", "INTEGER NOT NULL DEFAULT 0"},
    {"runs", "alloc_bytes", "INTEGER NOT NULL DEFAULT 0"},
    {"runs", "frees", "INTEGER NOT NULL DEFAULT 0"},
    {"sites", "self_instructions", "INTEGER"},
    {"sites", "allocs", "INTEGER NOT NULL DEFAULT 0"},
    {"sites", "alloc_bytes", "INTEGER NOT NULL DEFAULT 0"},
    {"sites", "frees", "INTEGER NOT NULL DEFAULT 0"},
    {"runs", "jit_samples_total", "INTEGER NOT NULL DEFAULT 0"},
    {"runs", "jit_samples_in_jit", "INTEGER NOT NULL DEFAULT 0"},
    {"runs", "input_size", "REAL"},
    {"ir_lines", "jit_instructions", "INTEGER"},
    {"ir_lines", "tier_passes", "INTEGER"},
};

/* whether TABLE has COLUMN, by PRAGMA table_info */
static int has_column(sqlite3 *db, const char *table, const char *column, int *have) {
  sqlite3_stmt *st = NULL;
  int rc;
  *have = 0;
  if (sqlite3_prepare_v2(db, "SELECT name FROM pragma_table_info(?1);", -1, &st, NULL) != SQLITE_OK) return 1;
  sqlite3_bind_text(st, 1, table, -1, SQLITE_STATIC);
  while ((rc = sqlite3_step(st)) == SQLITE_ROW)
    if (strcmp((const char *)sqlite3_column_text(st, 0), column) == 0) *have = 1;
  sqlite3_finalize(st);
  return rc == SQLITE_DONE ? 0 : 1;
}

static int migrate(sqlite3 *db) {
  sqlite3_stmt *st = NULL;
  sqlite3_int64 version = 0;
  size_t i;
  char sql[256];
  if (sqlite3_prepare_v2(db, "PRAGMA user_version;", -1, &st, NULL) != SQLITE_OK) return 1;
  if (sqlite3_step(st) == SQLITE_ROW) version = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  if (version > SCHEMA_VERSION) {
    fprintf(stderr, "prof2sql: database schema version %lld is newer than this prof2sql (version %d)\n", (long long)version,
            SCHEMA_VERSION);
    return 1;
  }
  if (exec(db, "BEGIN;") != 0) return 1;
  if (exec(db, "CREATE TABLE IF NOT EXISTS runs(run_id INTEGER PRIMARY KEY AUTOINCREMENT, source TEXT NOT NULL,"
               " imported_at TEXT NOT NULL DEFAULT (datetime('now')), format_version INTEGER NOT NULL,"
               " events INTEGER NOT NULL, threads INTEGER NOT NULL, open_calls INTEGER NOT NULL, machine TEXT,"
               " allocs INTEGER NOT NULL DEFAULT 0, alloc_bytes INTEGER NOT NULL DEFAULT 0, frees INTEGER NOT NULL DEFAULT 0);") != 0 ||
      exec(db, "CREATE TABLE IF NOT EXISTS sites(run_id INTEGER NOT NULL REFERENCES runs(run_id), site INTEGER NOT NULL,"
               " name TEXT NOT NULL, calls INTEGER NOT NULL, inclusive_ns INTEGER NOT NULL, exclusive_ns INTEGER NOT NULL,"
               " self_instructions INTEGER, allocs INTEGER NOT NULL DEFAULT 0, alloc_bytes INTEGER NOT NULL DEFAULT 0,"
               " frees INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (run_id, site));") != 0 ||
      exec(db, "CREATE TABLE IF NOT EXISTS jit_regions(run_id INTEGER NOT NULL REFERENCES runs(run_id), region INTEGER NOT NULL,"
               " site INTEGER NOT NULL, symbol TEXT NOT NULL, name TEXT NOT NULL, seq INTEGER NOT NULL, freed INTEGER NOT NULL,"
               " samples INTEGER NOT NULL, code BLOB NOT NULL, PRIMARY KEY (run_id, region));") != 0 ||
      exec(db, "CREATE TABLE IF NOT EXISTS jit_insns(run_id INTEGER NOT NULL, region INTEGER NOT NULL, offset INTEGER NOT NULL,"
               " length INTEGER NOT NULL, line INTEGER NOT NULL, samples INTEGER NOT NULL,"
               " PRIMARY KEY (run_id, region, offset), FOREIGN KEY (run_id, region) REFERENCES jit_regions(run_id, region));") != 0 ||
      exec(db, "CREATE TABLE IF NOT EXISTS ir_lines(run_id INTEGER NOT NULL REFERENCES runs(run_id), object TEXT NOT NULL,"
               " file TEXT NOT NULL, function TEXT NOT NULL, line INTEGER NOT NULL, instructions INTEGER NOT NULL,"
               " load_bytes INTEGER, store_bytes INTEGER, stack_load_bytes INTEGER, stack_store_bytes INTEGER, unsized INTEGER,"
               " PRIMARY KEY (run_id, object, file, function, line));") != 0)
    goto fail;
  for (i = 0; i < sizeof added_columns / sizeof added_columns[0]; i++) {
    const column_spec *c = &added_columns[i];
    int have;
    if (has_column(db, c->table, c->column, &have) != 0) goto fail;
    if (have) continue;
    snprintf(sql, sizeof sql, "ALTER TABLE %s ADD COLUMN %s %s;", c->table, c->column, c->decl);
    if (exec(db, sql) != 0) goto fail;
  }
  snprintf(sql, sizeof sql, "PRAGMA user_version = %d;", SCHEMA_VERSION);
  if (exec(db, sql) != 0) goto fail;
  return exec(db, "COMMIT;");
fail:
  exec(db, "ROLLBACK;");
  return 1;
}

/* ---- the JIT samples chunk (tid 0xFFFFFFFB), layout 1 ----
 *   u32 layout = 1; u32 regions; u64 total samples; u64 samples in the loops' code
 *   per region: u32 site; u32 seq; u32 freed; u32 nbytes; u32 ninsns; u32 symlen; u32 namelen; u64 samples;
 *               char symbol[symlen]; char name[namelen]; u8 code[nbytes]; ninsns x { u32 offset; u32 length; i32 line; u32 samples }
 * Written by export_jit_samples in lib/ast/nfcast_tier.cpp. */
typedef struct {
  const unsigned char *p, *end;
} cursor;

static int take(cursor *c, void *out, size_t n) {
  if ((size_t)(c->end - c->p) < n) return 0;
  if (out != NULL) memcpy(out, c->p, n);
  c->p += n;
  return 1;
}

static int store_jit(sqlite3 *db, sqlite3_int64 run_id, const importer *im) {
  cursor c;
  uint32_t layout, nregions, r;
  uint64_t total, in_jit;
  sqlite3_stmt *ins_reg = NULL, *ins_insn = NULL, *upd = NULL;
  int rc = 1;
  if (im->jit == NULL) return 0;
  c.p = im->jit;
  c.end = im->jit + im->jit_len;
  if (!take(&c, &layout, 4) || layout != 1 || !take(&c, &nregions, 4) || !take(&c, &total, 8) || !take(&c, &in_jit, 8))
    return die("bad JIT samples chunk (header)");
  if (sqlite3_prepare_v2(db, "UPDATE runs SET jit_samples_total = ?2, jit_samples_in_jit = ?3 WHERE run_id = ?1;", -1, &upd, NULL) !=
          SQLITE_OK ||
      sqlite3_prepare_v2(db,
                         "INSERT INTO jit_regions(run_id, region, site, symbol, name, seq, freed, samples, code)"
                         " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9);",
                         -1, &ins_reg, NULL) != SQLITE_OK ||
      sqlite3_prepare_v2(db, "INSERT INTO jit_insns(run_id, region, offset, length, line, samples) VALUES (?1, ?2, ?3, ?4, ?5, ?6);",
                         -1, &ins_insn, NULL) != SQLITE_OK)
    goto out;
  sqlite3_bind_int64(upd, 1, run_id);
  sqlite3_bind_int64(upd, 2, (sqlite3_int64)total);
  sqlite3_bind_int64(upd, 3, (sqlite3_int64)in_jit);
  if (sqlite3_step(upd) != SQLITE_DONE) goto out;
  for (r = 0; r < nregions; r++) {
    uint32_t h[7], k;
    uint64_t samples;
    const unsigned char *sym, *name, *code;
    if (!take(&c, h, sizeof h) || !take(&c, &samples, 8)) goto bad;
    sym = c.p;
    if (!take(&c, NULL, h[5])) goto bad;
    name = c.p;
    if (!take(&c, NULL, h[6])) goto bad;
    code = c.p;
    if (!take(&c, NULL, h[3])) goto bad;
    sqlite3_reset(ins_reg);
    sqlite3_bind_int64(ins_reg, 1, run_id);
    sqlite3_bind_int64(ins_reg, 2, (sqlite3_int64)r + 1);
    sqlite3_bind_int64(ins_reg, 3, (sqlite3_int64)h[0]);
    sqlite3_bind_text(ins_reg, 4, (const char *)sym, (int)h[5], SQLITE_STATIC);
    sqlite3_bind_text(ins_reg, 5, (const char *)name, (int)h[6], SQLITE_STATIC);
    sqlite3_bind_int64(ins_reg, 6, (sqlite3_int64)h[1]);
    sqlite3_bind_int64(ins_reg, 7, (sqlite3_int64)h[2]);
    sqlite3_bind_int64(ins_reg, 8, (sqlite3_int64)samples);
    sqlite3_bind_blob(ins_reg, 9, code, (int)h[3], SQLITE_STATIC);
    if (sqlite3_step(ins_reg) != SQLITE_DONE) goto out;
    for (k = 0; k < h[4]; k++) {
      uint32_t off, len, n;
      int32_t line;
      if (!take(&c, &off, 4) || !take(&c, &len, 4) || !take(&c, &line, 4) || !take(&c, &n, 4)) goto bad;
      sqlite3_reset(ins_insn);
      sqlite3_bind_int64(ins_insn, 1, run_id);
      sqlite3_bind_int64(ins_insn, 2, (sqlite3_int64)r + 1);
      sqlite3_bind_int64(ins_insn, 3, (sqlite3_int64)off);
      sqlite3_bind_int64(ins_insn, 4, (sqlite3_int64)len);
      sqlite3_bind_int64(ins_insn, 5, (sqlite3_int64)line);
      sqlite3_bind_int64(ins_insn, 6, (sqlite3_int64)n);
      if (sqlite3_step(ins_insn) != SQLITE_DONE) goto out;
    }
  }
  if (c.p != c.end) goto bad;
  rc = 0;
  goto out;
bad:
  fprintf(stderr, "prof2sql: bad JIT samples chunk (region %u)\n", (unsigned)r + 1);
out:
  sqlite3_finalize(upd);
  sqlite3_finalize(ins_reg);
  sqlite3_finalize(ins_insn);
  return rc;
}

/* ---- a callgrind-format file by line (--profile-ir): its self costs into ir_lines ---- */

#define IR_EVENTS 6
#define IR_MI IR_EVENTS /* nfcast's own events, each in its own column */
#define IR_CI (IR_EVENTS + 1)
#define IR_ALL (IR_EVENTS + 2)
static const char *const ir_event_names[IR_EVENTS] = {"Ir", "Dlb", "Dsb", "Slb", "Ssb", "Du"};

/* the name of a "(id) name", "(id)" or plain name field; NULL on a bad one */
static const char *ir_name(cg_table *t, const char *s) { return *s == '(' ? cg_name_ref(t, s) : s; }

static int set_name(char **dst, const char *name) {
  char *copy = name ? strdup(name) : NULL;
  if (copy == NULL) return 1;
  free(*dst);
  *dst = copy;
  return 0;
}

static int store_lines(sqlite3 *db, sqlite3_int64 run_id, FILE *f) {
  cg_table obs, files, fns; /* only their name compression tables are used */
  char *line = NULL, *ob = NULL, *fl = NULL, *cur_file = NULL, *fn = NULL;
  size_t cap = 0;
  ssize_t n;
  int column[16], ncolumns = 0, have_ir = 0, have_bytes = 0, have_mi = 0, have_ci = 0, saw_positions = 0, skip = 0, rc = 1;
  uint64_t pos = 0;
  const char *bad = NULL;
  sqlite3_stmt *ins = NULL;
  memset(&obs, 0, sizeof obs);
  memset(&files, 0, sizeof files);
  memset(&fns, 0, sizeof fns);
  /* a position has several cost lines (instructions, bytes; a file named again): they add up */
  if (sqlite3_prepare_v2(db,
                         "INSERT INTO ir_lines(run_id, object, file, function, line, instructions, load_bytes, store_bytes,"
                         " stack_load_bytes, stack_store_bytes, unsized, jit_instructions, tier_passes)"
                         " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)"
                         " ON CONFLICT(run_id, object, file, function, line) DO UPDATE SET"
                         " instructions = instructions + excluded.instructions, load_bytes = load_bytes + excluded.load_bytes,"
                         " store_bytes = store_bytes + excluded.store_bytes,"
                         " stack_load_bytes = stack_load_bytes + excluded.stack_load_bytes,"
                         " stack_store_bytes = stack_store_bytes + excluded.stack_store_bytes, unsized = unsized + excluded.unsized,"
                         " jit_instructions = jit_instructions + excluded.jit_instructions,"
                         " tier_passes = tier_passes + excluded.tier_passes;",
                         -1, &ins, NULL) != SQLITE_OK) {
    fprintf(stderr, "prof2sql: %s\n", sqlite3_errmsg(db));
    goto out;
  }
  while (bad == NULL && (n = getline(&line, &cap, f)) != -1) {
    char *s = line;
    if (n > 0 && s[n - 1] == '\n') s[n - 1] = '\0';
    if (strncmp(s, "positions:", 10) == 0) {
      if (strcmp(s + 10, " line") != 0) bad = "lines can only be imported from `positions: line`";
      saw_positions = 1;
    } else if (strncmp(s, "events:", 7) == 0) {
      char *tok, *save = NULL;
      int bytes = 0;
      for (tok = strtok_r(s + 7, " ", &save); tok && ncolumns < 16; tok = strtok_r(NULL, " ", &save), ncolumns++) {
        int k;
        column[ncolumns] = -1;
        for (k = 0; k < IR_EVENTS; k++)
          if (strcmp(tok, ir_event_names[k]) == 0) column[ncolumns] = k;
        if (strcmp(tok, "Mi") == 0) column[ncolumns] = IR_MI, have_mi = 1;
        if (strcmp(tok, "Ci") == 0) column[ncolumns] = IR_CI, have_ci = 1;
        if (column[ncolumns] == 0) have_ir = 1;
        else if (column[ncolumns] > 0 && column[ncolumns] < IR_EVENTS) bytes++;
      }
      have_bytes = bytes == IR_EVENTS - 1;
    } else if (strncmp(s, "ob=", 3) == 0) {
      if (set_name(&ob, ir_name(&obs, s + 3))) bad = "bad object name";
    } else if (strncmp(s, "fl=", 3) == 0) {
      if (set_name(&fl, ir_name(&files, s + 3)) || set_name(&cur_file, fl)) bad = "bad file name";
    } else if (strncmp(s, "fi=", 3) == 0 || strncmp(s, "fe=", 3) == 0) {
      if (set_name(&cur_file, ir_name(&files, s + 3))) bad = "bad file name";
    } else if (strncmp(s, "fn=", 3) == 0) {
      if (set_name(&fn, ir_name(&fns, s + 3)) || (fl && set_name(&cur_file, fl))) bad = "bad function name";
      /* a called object, file or function: its line may be the one that defines the name's id */
    } else if (strncmp(s, "cob=", 4) == 0) {
      if (!ir_name(&obs, s + 4)) bad = "bad object name";
    } else if (strncmp(s, "cfi=", 4) == 0 || strncmp(s, "cfl=", 4) == 0) {
      if (!ir_name(&files, s + 4)) bad = "bad file name";
    } else if (strncmp(s, "cfn=", 4) == 0) {
      if (!ir_name(&fns, s + 4)) bad = "bad function name";
    } else if (strncmp(s, "calls=", 6) == 0) {
      skip = 1;
    } else if (s[0] == '*' || s[0] == '+' || s[0] == '-' || (s[0] >= '0' && s[0] <= '9')) {
      uint64_t cost[IR_ALL] = {0};
      char *tok, *save = NULL;
      int i, k;
      tok = strtok_r(s, " ", &save);
      pos = cg_pos(tok, pos);
      if (skip) {
        skip = 0;
        continue;
      }
      for (i = 0; i < ncolumns && (tok = strtok_r(NULL, " ", &save)) != NULL; i++)
        if (column[i] >= 0) cost[column[i]] = strtoull(tok, NULL, 10);
      if (!saw_positions || !have_ir || fn == NULL) {
        bad = "a cost line before positions, events: Ir and fn=";
        continue;
      }
      sqlite3_reset(ins);
      sqlite3_bind_int64(ins, 1, run_id);
      sqlite3_bind_text(ins, 2, ob ? ob : "", -1, SQLITE_STATIC);
      sqlite3_bind_text(ins, 3, cur_file ? cur_file : "", -1, SQLITE_STATIC);
      sqlite3_bind_text(ins, 4, fn, -1, SQLITE_STATIC);
      sqlite3_bind_int64(ins, 5, (sqlite3_int64)pos);
      sqlite3_bind_int64(ins, 6, (sqlite3_int64)cost[0]);
      for (k = 1; k < IR_EVENTS; k++) {
        if (have_bytes) sqlite3_bind_int64(ins, 6 + k, (sqlite3_int64)cost[k]);
        else sqlite3_bind_null(ins, 6 + k);
      }
      if (have_mi) sqlite3_bind_int64(ins, 12, (sqlite3_int64)cost[IR_MI]);
      else sqlite3_bind_null(ins, 12);
      if (have_ci) sqlite3_bind_int64(ins, 13, (sqlite3_int64)cost[IR_CI]);
      else sqlite3_bind_null(ins, 13);
      if (sqlite3_step(ins) != SQLITE_DONE) bad = sqlite3_errmsg(db);
    }
  }
  if (bad == NULL && ferror(f)) bad = "read error";
  if (bad == NULL && !(saw_positions && have_ir)) bad = "no positions and events: Ir lines";
  if (bad != NULL) fprintf(stderr, "prof2sql: %s\n", bad);
  else rc = 0;
out:
  sqlite3_finalize(ins);
  free(line);
  free(ob);
  free(fl);
  free(cur_file);
  free(fn);
  free_callgrind(&obs);
  free_callgrind(&files);
  free_callgrind(&fns);
  return rc;
}

/* whether F's positions are lines (--profile-ir), rather than the instr line of --dump-instr=yes; F is rewound */
static int by_line(FILE *f) {
  char buf[256];
  int r = 0;
  while (fgets(buf, sizeof buf, f) != NULL)
    if (strncmp(buf, "positions:", 10) == 0) {
      r = strcmp(buf + 10, " line\n") == 0;
      break;
    }
  rewind(f);
  return r;
}

/* The run of IM (read from SOURCE), and the lines of LINES when not NULL, in one transaction. */
static int store(sqlite3 *db, const char *source, const importer *im, uint32_t version, FILE *lines, double input_size) {
  sqlite3_stmt *ins_run = NULL, *ins_site = NULL;
  sqlite3_int64 run_id;
  size_t i;
  int rc = 1;
  if (exec(db, "BEGIN;") != 0) return 1;
  if (sqlite3_prepare_v2(db,
                         "INSERT INTO runs(source, format_version, events, threads, open_calls, machine, allocs, alloc_bytes, frees)"
                         " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9);",
                         -1, &ins_run, NULL) != SQLITE_OK)
    goto out;
  sqlite3_bind_text(ins_run, 1, source, -1, SQLITE_STATIC);
  sqlite3_bind_int64(ins_run, 2, (sqlite3_int64)version);
  sqlite3_bind_int64(ins_run, 3, (sqlite3_int64)im->events);
  sqlite3_bind_int64(ins_run, 4, (sqlite3_int64)im->nthreads);
  sqlite3_bind_int64(ins_run, 5, (sqlite3_int64)im->open_calls);
  if (im->machine != NULL) sqlite3_bind_text(ins_run, 6, im->machine, -1, SQLITE_STATIC);
  else sqlite3_bind_null(ins_run, 6);
  sqlite3_bind_int64(ins_run, 7, (sqlite3_int64)im->allocs);
  sqlite3_bind_int64(ins_run, 8, (sqlite3_int64)im->alloc_bytes);
  sqlite3_bind_int64(ins_run, 9, (sqlite3_int64)im->frees);
  if (sqlite3_step(ins_run) != SQLITE_DONE) goto out;
  run_id = sqlite3_last_insert_rowid(db);
  if (input_size > 0) {
    sqlite3_stmt *up = NULL;
    int ok = sqlite3_prepare_v2(db, "UPDATE runs SET input_size = ?2 WHERE run_id = ?1;", -1, &up, NULL) == SQLITE_OK &&
             sqlite3_bind_int64(up, 1, run_id) == SQLITE_OK && sqlite3_bind_double(up, 2, input_size) == SQLITE_OK &&
             sqlite3_step(up) == SQLITE_DONE;
    sqlite3_finalize(up);
    if (!ok) goto out;
  }
  if (sqlite3_prepare_v2(db,
                         "INSERT INTO sites(run_id, site, name, calls, inclusive_ns, exclusive_ns, self_instructions, allocs, alloc_bytes, frees)"
                         " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10);",
                         -1, &ins_site, NULL) != SQLITE_OK)
    goto out;
  for (i = 0; i < im->sites.cap; i++) {
    const site_stat *s = &im->sites.slots[i];
    const char *name;
    if (!s->used) continue;
    if (s->site == SITE_OUTSIDE) name = "(outside)";
    else if (s->site == SITE_OVERFLOW) name = "(overflow)";
    else name = s->name ? s->name : "";
    sqlite3_reset(ins_site);
    sqlite3_bind_int64(ins_site, 1, run_id);
    sqlite3_bind_int64(ins_site, 2, (sqlite3_int64)s->site);
    sqlite3_bind_text(ins_site, 3, name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(ins_site, 4, (sqlite3_int64)s->calls);
    sqlite3_bind_int64(ins_site, 5, (sqlite3_int64)s->inclusive_ns);
    sqlite3_bind_int64(ins_site, 6, (sqlite3_int64)s->exclusive_ns);
    if (s->has_self) sqlite3_bind_int64(ins_site, 7, (sqlite3_int64)s->self_ir);
    else sqlite3_bind_null(ins_site, 7);
    sqlite3_bind_int64(ins_site, 8, (sqlite3_int64)s->allocs);
    sqlite3_bind_int64(ins_site, 9, (sqlite3_int64)s->alloc_bytes);
    sqlite3_bind_int64(ins_site, 10, (sqlite3_int64)s->frees);
    if (sqlite3_step(ins_site) != SQLITE_DONE) goto out;
  }
  if (store_jit(db, run_id, im) != 0) goto out;
  if (lines != NULL && store_lines(db, run_id, lines) != 0) goto out;
  rc = 0;
out:
  sqlite3_finalize(ins_run);
  sqlite3_finalize(ins_site);
  if (rc != 0) {
    /* a bad JIT chunk or line file has said why already */
    if (sqlite3_errcode(db) != SQLITE_OK && sqlite3_errcode(db) != SQLITE_DONE) fprintf(stderr, "prof2sql: %s\n", sqlite3_errmsg(db));
    exec(db, "ROLLBACK;");
    return 1;
  }
  return exec(db, "COMMIT;");
}

static void free_importer(importer *im) {
  size_t i;
  for (i = 0; i < im->nthreads; i++) free(im->threads[i].stack);
  free(im->threads);
  for (i = 0; i < im->sites.cap; i++) free(im->sites.slots[i].name);
  free(im->sites.slots);
  free(im->machine);
  free(im->jit);
}

int main(int argc, char **argv) {
  FILE *f;
  sqlite3 *db = NULL;
  importer im;
  uint32_t version = 0;
  FILE *lines = NULL;
  char head[20] = {0};
  double input_size = 0;
  int rc, i;
  for (i = 1; i + 1 < argc; i++) {
    char *end;
    if (strcmp(argv[i], "--size") != 0) continue;
    input_size = strtod(argv[i + 1], &end);
    if (*end != '\0' || !(input_size > 0)) return die("--size needs a positive number");
    memmove(&argv[i], &argv[i + 2], (size_t)(argc - i - 2) * sizeof *argv);
    argc -= 2;
    break;
  }
  if (argc != 3 && argc != 4) return die("usage: prof2sql PROFILE DB [CALLGRIND_OUT | LINES], or prof2sql LINES DB");
  f = fopen(argv[1], "rb");
  if (f == NULL) {
    fprintf(stderr, "prof2sql: cannot open %s: %s\n", argv[1], strerror(errno));
    return 1;
  }
  memset(&im, 0, sizeof im);
  if (fread(head, 1, sizeof head - 2, f) == sizeof head - 2 && strcmp(head, "# callgrind format") == 0) {
    /* lines alone: a run with no events */
    if (argc != 3) {
      fclose(f);
      return die("a callgrind-format PROFILE takes no third argument");
    }
    rewind(f);
    lines = f;
  } else {
    rewind(f);
    rc = read_profile(f, &im, &version);
    fclose(f);
    if (rc != 0) {
      free_importer(&im);
      return rc;
    }
  }
  if (argc == 4) {
    cg_table cg;
    FILE *cf = fopen(argv[3], "rb");
    if (cf == NULL) {
      fprintf(stderr, "prof2sql: cannot open %s: %s\n", argv[3], strerror(errno));
      free_importer(&im);
      return 1;
    }
    if (by_line(cf)) {
      lines = cf;
    } else {
      memset(&cg, 0, sizeof cg);
      rc = read_callgrind(cf, &cg);
      fclose(cf);
      if (rc == 0) map_callgrind(&im, &cg);
      free_callgrind(&cg);
      if (rc != 0) {
        free_importer(&im);
        return rc;
      }
    }
  }
  if (sqlite3_open(argv[2], &db) != SQLITE_OK) {
    fprintf(stderr, "prof2sql: cannot open %s: %s\n", argv[2], sqlite3_errmsg(db));
    sqlite3_close(db);
    free_importer(&im);
    if (lines != NULL) fclose(lines);
    return 1;
  }
  rc = migrate(db);
  if (rc == 0) rc = store(db, argv[1], &im, version, lines, input_size);
  sqlite3_close(db);
  if (lines != NULL) fclose(lines);
  free_importer(&im);
  return rc;
}
