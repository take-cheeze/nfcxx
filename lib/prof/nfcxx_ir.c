/* The runtime of --profile-ir: block counters to instruction counts per source line, in callgrind's format
 * (docs/notes/profile-ir.md).
 *
 * scripts/pathb-ircount.rb gives each object a descriptor (struct nfcxx_ir_desc): its segment counters, the flag that gates
 * them, and the tables that say, per segment, how many of its instructions each (function, file, line) has, and which
 * direct calls it makes. An .init_array entry of the object calls __nfcxx_ir_register with it before main.
 *
 * Start-up configuration: the first registration reads NFCXX_PROFILE_IR. When it names a file, every registered object's
 * flag is set, so its gated counters count, and the file is written at exit (atexit): "%p" in the name is the process id.
 * When it is unset or empty, the flags stay 0 and gated counters only test them.
 *
 * The file: Ir (instructions retired) per line of each counted function, its object (dladdr), and its direct calls with their
 * counts. The inclusive cost of a call is estimated as gprof does: the callee's cost (its own instructions and those of what it
 * calls) shared out among its calls, a recursive cycle taken as one function. Code that was not compiled with --profile-ir
 * (libc, say) counts nothing, so calls into it have no cost.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct nfcxx_ir_desc {
  uint64_t version, nseg;
  uint64_t *cnt;
  uint8_t *on;
  const char *str;
  const uint32_t *cost; /* {seg, fn, file, line, ninstr} */
  uint64_t ncost;
  const uint32_t *call; /* {seg, fn, file, line, callee} */
  uint64_t ncall;
  struct nfcxx_ir_desc *next;
};

void __nfcxx_ir_register(struct nfcxx_ir_desc *d);

static struct nfcxx_ir_desc *descs;
static int state = -1; /* -1: not read yet, 0: off, 1: on */
static char *out_path;

extern char *__cxa_demangle(const char *, char *, size_t *, int *) __attribute__((weak));

/* ---- functions by name, over all objects ---- */

typedef struct {
  const char *name;
  uint64_t self, calls_in, ext_calls_in, incl;
  int scc, index, low, onstack;
  uint32_t *out; /* edge indices */
  size_t nout, cout;
} Fn;

typedef struct {
  uint32_t from, to;
  uint64_t calls;
  uint64_t incl;
} Edge;

static Fn *fns;
static size_t nfns, cfns;
static uint32_t *slots;
static size_t nslots;
static Edge *edges;
static size_t nedges, cedges;

static uint64_t strhash(const char *s) {
  uint64_t h = 1469598103934665603ULL;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
  return h;
}

static void *grow(void *p, size_t *cap, size_t n, size_t size) {
  if (n < *cap) return p;
  *cap = *cap ? *cap * 2 : 64;
  p = realloc(p, *cap * size);
  if (!p) abort();
  return p;
}

static uint32_t fn_id(const char *name) {
  if (nfns * 2 >= nslots) {
    size_t ns = nslots ? nslots * 2 : 1024;
    uint32_t *sl = calloc(ns, sizeof *sl);
    if (!sl) abort();
    for (size_t i = 0; i < nfns; i++) {
      size_t j = strhash(fns[i].name) & (ns - 1);
      while (sl[j]) j = (j + 1) & (ns - 1);
      sl[j] = (uint32_t)i + 1;
    }
    free(slots);
    slots = sl;
    nslots = ns;
  }
  size_t j = strhash(name) & (nslots - 1);
  while (slots[j]) {
    if (!strcmp(fns[slots[j] - 1].name, name)) return slots[j] - 1;
    j = (j + 1) & (nslots - 1);
  }
  fns = grow(fns, &cfns, nfns, sizeof *fns);
  memset(&fns[nfns], 0, sizeof fns[nfns]);
  fns[nfns].name = name;
  fns[nfns].index = -1;
  slots[j] = (uint32_t)nfns + 1;
  return (uint32_t)nfns++;
}

/* ---- the gprof estimate: Tarjan's SCCs come out callees first ---- */

static int tarjan_index;
static uint32_t *stack;
static size_t nstack, cstack;
static int nscc;
static uint64_t *scc_self, *scc_ext, *scc_incl;

static void strong(uint32_t v) {
  /* iterative Tarjan: frames of (node, next edge) */
  typedef struct {
    uint32_t v;
    size_t e;
  } Fr;
  Fr *work = NULL;
  size_t nw = 0, cw = 0;
  work = grow(work, &cw, nw, sizeof *work);
  work[nw++] = (Fr){v, 0};
  fns[v].index = fns[v].low = tarjan_index++;
  stack = grow(stack, &cstack, nstack, sizeof *stack);
  stack[nstack++] = v;
  fns[v].onstack = 1;
  while (nw) {
    Fr *f = &work[nw - 1];
    Fn *n = &fns[f->v];
    if (f->e < n->nout) {
      uint32_t w = edges[n->out[f->e++]].to;
      if (fns[w].index < 0) {
        fns[w].index = fns[w].low = tarjan_index++;
        stack = grow(stack, &cstack, nstack, sizeof *stack);
        stack[nstack++] = w;
        fns[w].onstack = 1;
        work = grow(work, &cw, nw, sizeof *work);
        work[nw++] = (Fr){w, 0};
      } else if (fns[w].onstack && fns[w].index < n->low) {
        n->low = fns[w].index;
      }
      continue;
    }
    if (n->low == n->index) {
      uint32_t w;
      do {
        w = stack[--nstack];
        fns[w].onstack = 0;
        fns[w].scc = nscc;
      } while (w != f->v);
      nscc++;
    }
    uint32_t done = f->v;
    nw--;
    if (nw && fns[done].low < fns[work[nw - 1].v].low) fns[work[nw - 1].v].low = fns[done].low;
  }
  free(work);
}

static void estimate(void) {
  for (size_t i = 0; i < nedges; i++) {
    Fn *f = &fns[edges[i].from];
    f->out = grow(f->out, &f->cout, f->nout, sizeof *f->out);
    f->out[f->nout++] = (uint32_t)i;
  }
  for (size_t v = 0; v < nfns; v++)
    if (fns[v].index < 0) strong((uint32_t)v);
  scc_self = calloc((size_t)nscc + 1, sizeof *scc_self);
  scc_ext = calloc((size_t)nscc + 1, sizeof *scc_ext);
  scc_incl = calloc((size_t)nscc + 1, sizeof *scc_incl);
  if (!scc_self || !scc_ext || !scc_incl) abort();
  for (size_t v = 0; v < nfns; v++) scc_self[fns[v].scc] += fns[v].self;
  for (size_t i = 0; i < nedges; i++)
    if (fns[edges[i].from].scc != fns[edges[i].to].scc) scc_ext[fns[edges[i].to].scc] += edges[i].calls;
  /* SCC numbers grow from callees to callers: an SCC's callees are done before it */
  uint64_t *sum = calloc((size_t)nscc + 1, sizeof *sum);
  if (!sum) abort();
  for (int s = 0; s < nscc; s++) sum[s] = scc_self[s];
  /* edges grouped by the caller's SCC, in SCC order */
  for (int s = 0; s < nscc; s++) {
    for (size_t i = 0; i < nedges; i++) {
      int a = fns[edges[i].from].scc, b = fns[edges[i].to].scc;
      if (a != s || a == b) continue;
      double share = scc_ext[b] ? (double)scc_incl[b] * (double)edges[i].calls / (double)scc_ext[b] : 0;
      edges[i].incl = (uint64_t)(share + 0.5);
      sum[s] += edges[i].incl;
    }
    scc_incl[s] = sum[s];
  }
  free(sum);
}

/* ---- the file ---- */

static const char *demangled(const char *raw, char **owned) {
  *owned = NULL;
  /* libstdc++'s demangler: linked in, or else loaded now (a C++ program that needs nothing else of libstdc++ is linked
   * without it under --as-needed, so the weak reference stays null) */
  typedef char *(*demangle_fn)(const char *, char *, size_t *, int *);
  static demangle_fn dm;
  static int looked;
  if (!looked) {
    looked = 1;
    dm = __cxa_demangle;
    if (!dm) {
      void *h = dlopen("libstdc++.so.6", RTLD_LAZY);
      if (h) dm = (demangle_fn)dlsym(h, "__cxa_demangle");
    }
  }
  if (dm && raw[0] == '_' && raw[1] == 'Z') {
    int st = 0;
    char *d = dm(raw, NULL, NULL, &st);
    if (d && st == 0) return *owned = d;
    free(d);
  }
  return raw;
}

/* callgrind's name compression: "(id) name" the first time, "(id)" after */
typedef struct {
  const char **v;
  size_t n, cap;
} Names;

static void put_name(FILE *f, const char *key, const char *name, Names *t) {
  for (size_t i = 0; i < t->n; i++)
    if (!strcmp(t->v[i], name)) {
      fprintf(f, "%s=(%zu)\n", key, i + 1);
      return;
    }
  t->v = grow(t->v, &t->cap, t->n, sizeof *t->v);
  t->v[t->n++] = name;
  fprintf(f, "%s=(%zu) %s\n", key, t->n, name);
}

static void write_profile(void) {
  if (!out_path) return;
  /* totals per function, and the call edges, over all objects */
  for (struct nfcxx_ir_desc *d = descs; d; d = d->next) {
    for (uint64_t i = 0; i < d->ncost; i++) {
      const uint32_t *c = d->cost + 5 * i;
      uint32_t id = fn_id(d->str + c[1]); /* before fns is read: fn_id may move it */
      fns[id].self += d->cnt[c[0]] * c[4];
    }
    for (uint64_t i = 0; i < d->ncall; i++) {
      const uint32_t *c = d->call + 5 * i;
      uint64_t n = d->cnt[c[0]];
      if (!n) continue;
      uint32_t from = fn_id(d->str + c[1]), to = fn_id(d->str + c[4]);
      fns[to].calls_in += n;
      size_t k;
      for (k = 0; k < nedges; k++)
        if (edges[k].from == from && edges[k].to == to) break;
      if (k == nedges) {
        edges = grow(edges, &cedges, nedges, sizeof *edges);
        edges[nedges++] = (Edge){from, to, 0, 0};
      }
      edges[k].calls += n;
    }
  }
  estimate();

  char path[4096];
  size_t w = 0;
  for (const char *p = out_path; *p && w + 24 < sizeof path; p++) {
    if (p[0] == '%' && p[1] == 'p') {
      w += (size_t)snprintf(path + w, sizeof path - w, "%d", (int)getpid());
      p++;
    } else {
      path[w++] = *p;
    }
  }
  path[w] = 0;
  FILE *f = fopen(path, "w");
  if (!f) {
    fprintf(stderr, "nfcxx_ir: cannot write %s\n", path);
    return;
  }
  uint64_t total = 0;
  for (size_t i = 0; i < nfns; i++) total += fns[i].self;
  fprintf(f, "# callgrind format\nversion: 1\ncreator: nfcxx --profile-ir\npid: %d\ncmd:", (int)getpid());
  FILE *cl = fopen("/proc/self/cmdline", "r");
  if (cl) {
    int ch;
    fputc(' ', f);
    while ((ch = fgetc(cl)) != EOF) fputc(ch ? ch : ' ', f);
    fclose(cl);
  }
  fprintf(f, "\npart: 1\n\npositions: line\nevents: Ir\nsummary: %llu\ntotals: %llu\n", (unsigned long long)total,
          (unsigned long long)total);

  Names obs = {0}, fls = {0}, fnn = {0}; /* the names stay allocated until exit */
  for (struct nfcxx_ir_desc *d = descs; d; d = d->next) {
    Dl_info di;
    const char *ob = dladdr(d, &di) && di.dli_fname && strchr(di.dli_fname, '/') ? di.dli_fname : NULL;
    char exe[4096];
    if (!ob) {
      ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
      exe[n > 0 ? n : 0] = 0;
      ob = exe;
    }
    ob = strdup(ob);
    /* the tables are grouped by function, in the order of the assembly; every function has cost entries */
    uint64_t ci = 0, ki = 0;
    while (ci < d->ncost) {
      uint32_t fnoff = d->cost[5 * ci + 1];
      uint64_t c0 = ci, k0 = ki, self = 0;
      while (ci < d->ncost && d->cost[5 * ci + 1] == fnoff) self += d->cnt[d->cost[5 * ci]] * d->cost[5 * ci + 4], ci++;
      while (ki < d->ncall && d->call[5 * ki + 1] == fnoff) ki++;
      if (!self) continue; /* never ran */
      char *own;
      const char *cur = d->str + d->cost[5 * c0 + 2];
      fputc('\n', f);
      put_name(f, "ob", ob, &obs);
      put_name(f, "fl", cur, &fls);
      put_name(f, "fn", demangled(d->str + fnoff, &own), &fnn);
      for (uint64_t k = c0; k < ci; k++) {
        const uint32_t *c = d->cost + 5 * k;
        uint64_t n = d->cnt[c[0]] * c[4];
        if (!n) continue;
        if (strcmp(cur, d->str + c[2])) put_name(f, "fi", cur = d->str + c[2], &fls);
        fprintf(f, "%u %llu\n", c[3], (unsigned long long)n);
      }
      for (uint64_t k = k0; k < ki; k++) {
        const uint32_t *c = d->call + 5 * k;
        uint64_t n = d->cnt[c[0]];
        if (!n) continue;
        if (strcmp(cur, d->str + c[2])) put_name(f, "fi", cur = d->str + c[2], &fls);
        uint32_t from = fn_id(d->str + c[1]), to = fn_id(d->str + c[4]);
        uint64_t incl = 0;
        for (size_t e = 0; e < nedges; e++)
          if (edges[e].from == from && edges[e].to == to) {
            /* the edge's estimate, shared among its call sites by their counts */
            incl = edges[e].calls ? (uint64_t)((double)edges[e].incl * (double)n / (double)edges[e].calls + 0.5) : 0;
            break;
          }
        put_name(f, "cfn", demangled(d->str + c[4], &own), &fnn);
        fprintf(f, "calls=%llu 0\n%u %llu\n", (unsigned long long)n, c[3], (unsigned long long)incl);
      }
    }
  }
  fclose(f);
}

void __nfcxx_ir_register(struct nfcxx_ir_desc *d) {
  if (state < 0) {
    const char *p = getenv("NFCXX_PROFILE_IR");
    state = p && *p;
    if (state) {
      out_path = strdup(p);
      atexit(write_profile);
    }
  }
  if (!state || d->version != 1) return;
  *d->on = 1;
  d->next = descs;
  descs = d;
}
