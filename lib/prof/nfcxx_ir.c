/* The runtime of --profile-ir: block counters to instruction counts per source line, in callgrind's format
 * (docs/notes/profile-ir.md).
 *
 * scripts/pathb-ircount.rb gives each object a descriptor (struct nfcxx_ir_desc): its segment counters, the flag that gates
 * them, where the counters live (global, atomic, or per thread), and the tables that say, per segment, how many of its
 * instructions each (function, file, line) has, and which direct calls it makes. An .init_array entry of the object calls
 * __nfcxx_ir_register with it before main, and a .fini_array entry calls __nfcxx_ir_unregister when it is unloaded.
 *
 * Start-up configuration: the first registration reads NFCXX_PROFILE_IR. When it names a file, every registered object's
 * flag is set, so its gated counters count, and the file is written at exit (atexit): "%p" in the name is the process id.
 * When it is unset or empty, the flags stay 0 and gated counters only test them.
 *
 * One state per process: every object linked with --profile-ir carries a copy of this runtime (a program and its shared
 * libraries), and every copy uses the state that dlsym(RTLD_DEFAULT, "__nfcxx_ir_state") finds first (the program's: its link
 * exports it), so one file is written.
 *
 * Per-thread counters (storage tls, the default in executables): each thread's counters are in its static TLS block. The
 * runtime keeps where they are, per thread and object, in a registry: the main thread's at registration, a new thread's when it
 * starts (pthread_create is wrapped, its start routine runs behind a trampoline). A thread's counts are added to the object's
 * totals (.Lnfcxx_ir_cnt) when it exits (a pthread key's destructor), and those of the threads still running when the file is
 * written. A thread that pthread_create did not make (a raw clone) counts into a block the registry does not know: lost.
 *
 * fork: the child keeps counting from zero (pthread_atfork), with only the forking thread, and writes its own file: the path
 * with "%p" as its process id, or the path with ".PID" appended when it has no "%p".
 *
 * The file: Ir (instructions retired) per line of each counted function, its object (dladdr), and its direct calls with their
 * counts. The inclusive cost of a call is estimated as gprof does: the callee's cost (its own instructions and those of what it
 * calls) shared out among its calls, a recursive cycle taken as one function. Code that was not compiled with --profile-ir
 * (libc, say) counts nothing, so calls into it have no cost. A function name that starts with \001 in the tables is local to
 * its object (static): it is told apart from functions of the same name in other objects.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { STORE_GLOBAL, STORE_TLS, STORE_ATOMIC };

struct nfcxx_ir_desc { /* version 3, as scripts/pathb-ircount.rb writes it (2: no mem table) */
  uint64_t version, nseg;
  uint64_t *cnt; /* the counts (tls: of the threads that have exited) */
  uint8_t *on;
  const char *str;
  const uint32_t *cost; /* {seg, fn, file, line, ninstr} */
  uint64_t ncost;
  const uint32_t *call; /* {seg, fn, file, line, callee} */
  uint64_t ncall;
  uint64_t unused;
  uint64_t storage;
  uint64_t *(*tls)(void); /* tls: the calling thread's counters */
  uint64_t str_len;
  const uint32_t *mem; /* {counter, fn, file, line, load, store, stack load, stack store, unknown}: per count */
  uint64_t nmem;
};

typedef struct Obj { /* a registered object */
  struct nfcxx_ir_desc *d; /* its descriptor, or a copy owned here once it is unloaded */
  struct nfcxx_ir_desc *orig;
  char *ob;                /* its file */
  struct Obj *next;
} Obj;

typedef struct Block { /* one thread's counters of one tls object */
  Obj *o;
  uint64_t *arr;
  pthread_t th;
  struct Block *next;
} Block;

struct nfcxx_ir_state {
  pthread_mutex_t lock;
  int config; /* -1: NFCXX_PROFILE_IR not read yet, 0: off, 1: on */
  int written, any_tls, key_made, bytes; /* bytes: NFCXX_PROFILE_IR_BYTES, the byte events too */
  char *out_path;
  Obj *objs;
  Block *blocks;
  pthread_key_t key;
};

void __nfcxx_ir_register(struct nfcxx_ir_desc *d);
void __nfcxx_ir_unregister(struct nfcxx_ir_desc *d);
__attribute__((visibility("default"))) struct nfcxx_ir_state __nfcxx_ir_state = {PTHREAD_MUTEX_INITIALIZER, -1, 0, 0, 0, 0, NULL,
                                                                                    NULL, NULL, 0};

static struct nfcxx_ir_state *st(void) {
  static struct nfcxx_ir_state *s;
  if (!s) {
    void *p = dlsym(RTLD_DEFAULT, "__nfcxx_ir_state");
    s = p ? (struct nfcxx_ir_state *)p : &__nfcxx_ir_state;
  }
  return s;
}

extern char *__cxa_demangle(const char *, char *, size_t *, int *) __attribute__((weak));

/* ---- functions by name, over all objects ---- */

typedef struct {
  const char *name; /* the key: a local function's name with its object */
  const char *disp; /* the name to show */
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
static uint32_t *eslots; /* edge index + 1, by (from, to) */
static size_t neslots;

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

static uint32_t fn_id_key(const char *name, const char *disp) {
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
  fns[nfns].disp = disp;
  fns[nfns].index = -1;
  slots[j] = (uint32_t)nfns + 1;
  return (uint32_t)nfns++;
}

/* a function of object o by its name in the tables: a local one (\001NAME) is keyed with its object */
static uint32_t fn_id(Obj *o, const char *name) {
  if (name[0] != 1) return fn_id_key(name, name);
  char key[4096];
  snprintf(key, sizeof key, "%s\001%p", name + 1, (void *)o);
  size_t j0 = nfns;
  uint32_t id = fn_id_key(key, name + 1);
  if (id == j0) fns[id].name = strdup(key); /* new: keep the key */
  return id;
}

static Edge *edge(uint32_t from, uint32_t to) {
  if (nedges * 2 >= neslots) {
    size_t ns = neslots ? neslots * 2 : 1024;
    uint32_t *sl = calloc(ns, sizeof *sl);
    if (!sl) abort();
    for (size_t i = 0; i < nedges; i++) {
      size_t j = ((uint64_t)edges[i].from * 0x9E3779B97F4A7C15ULL ^ edges[i].to) & (ns - 1);
      while (sl[j]) j = (j + 1) & (ns - 1);
      sl[j] = (uint32_t)i + 1;
    }
    free(eslots);
    eslots = sl;
    neslots = ns;
  }
  size_t j = ((uint64_t)from * 0x9E3779B97F4A7C15ULL ^ to) & (neslots - 1);
  while (eslots[j]) {
    Edge *e = &edges[eslots[j] - 1];
    if (e->from == from && e->to == to) return e;
    j = (j + 1) & (neslots - 1);
  }
  edges = grow(edges, &cedges, nedges, sizeof *edges);
  edges[nedges] = (Edge){from, to, 0, 0};
  eslots[j] = (uint32_t)nedges + 1;
  return &edges[nedges++];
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

/* fold the counts of every thread still registered into the objects' totals (under the lock) */
static void fold_blocks(struct nfcxx_ir_state *s, pthread_t only, int only_set) {
  Block **pp = &s->blocks;
  while (*pp) {
    Block *b = *pp;
    if (only_set && !pthread_equal(b->th, only)) {
      pp = &b->next;
      continue;
    }
    for (uint64_t i = 0; i < b->o->d->nseg; i++) b->o->d->cnt[i] += b->arr[i];
    *pp = b->next;
    free(b);
  }
}

static void write_profile(void) {
  struct nfcxx_ir_state *s = st();
  pthread_mutex_lock(&s->lock);
  if (!s->out_path || s->written) {
    pthread_mutex_unlock(&s->lock);
    return;
  }
  s->written = 1;
  fold_blocks(s, pthread_self(), 0);
  /* totals per function, and the call edges, over all objects */
  for (Obj *o = s->objs; o; o = o->next) {
    struct nfcxx_ir_desc *d = o->d;
    for (uint64_t i = 0; i < d->ncost; i++) {
      const uint32_t *c = d->cost + 5 * i;
      uint32_t id = fn_id(o, d->str + c[1]); /* before fns is read: fn_id may move it */
      fns[id].self += d->cnt[c[0]] * c[4];
    }
    for (uint64_t i = 0; i < d->ncall; i++) {
      const uint32_t *c = d->call + 5 * i;
      uint64_t n = d->cnt[c[0]];
      if (!n) continue;
      uint32_t from = fn_id(o, d->str + c[1]), to = fn_id(o, d->str + c[4]);
      fns[to].calls_in += n;
      edge(from, to)->calls += n;
    }
  }
  estimate();

  char path[4096];
  size_t w = 0;
  int has_pid = 0;
  for (const char *p = s->out_path; *p && w + 24 < sizeof path; p++) {
    if (p[0] == '%' && p[1] == 'p') {
      w += (size_t)snprintf(path + w, sizeof path - w, "%d", (int)getpid());
      p++;
      has_pid = 1;
    } else {
      path[w++] = *p;
    }
  }
  path[w] = 0;
  if (!has_pid && s->config == 2) snprintf(path + w, sizeof path - w, ".%d", (int)getpid()); /* a forked child */
  FILE *f = fopen(path, "w");
  if (!f) {
    fprintf(stderr, "nfcxx_ir: cannot write %s\n", path);
    pthread_mutex_unlock(&s->lock);
    return;
  }
  uint64_t total = 0;
  for (size_t i = 0; i < nfns; i++) total += fns[i].self;
  uint64_t tb[5] = {0};
  if (s->bytes)
    for (Obj *o = s->objs; o; o = o->next) {
      struct nfcxx_ir_desc *d = o->d;
      for (uint64_t i = 0; d->version >= 3 && i < d->nmem; i++) {
        const uint32_t *c = d->mem + 9 * i;
        for (int j = 0; j < 5; j++) tb[j] += d->cnt[c[0]] * c[4 + j];
      }
    }
  fprintf(f, "# callgrind format\nversion: 1\ncreator: nfcxx --profile-ir\npid: %d\ncmd:", (int)getpid());
  FILE *cl = fopen("/proc/self/cmdline", "r");
  if (cl) {
    int ch;
    fputc(' ', f);
    while ((ch = fgetc(cl)) != EOF) fputc(ch ? ch : ' ', f);
    fclose(cl);
  }
  char sum[160];
  int sl = snprintf(sum, sizeof sum, "%llu", (unsigned long long)total);
  for (int j = 0; s->bytes && j < 5; j++) sl += snprintf(sum + sl, sizeof sum - (size_t)sl, " %llu", (unsigned long long)tb[j]);
  fprintf(f, "\npart: 1\n\npositions: line\nevents: Ir%s\nsummary: %s\ntotals: %s\n", s->bytes ? " Dlb Dsb Slb Ssb Du" : "",
          sum, sum);

  Names obs = {0}, fls = {0}, fnn = {0}; /* the names stay allocated until exit */
  for (Obj *o = s->objs; o; o = o->next) {
    struct nfcxx_ir_desc *d = o->d;
    /* the tables are grouped by function, in the order of the assembly; every function has cost entries */
    uint64_t ci = 0, ki = 0, mi = 0, nmem = s->bytes && d->version >= 3 ? d->nmem : 0;
    while (ci < d->ncost) {
      uint32_t fnoff = d->cost[5 * ci + 1];
      uint64_t c0 = ci, k0 = ki, self = 0;
      while (ci < d->ncost && d->cost[5 * ci + 1] == fnoff) self += d->cnt[d->cost[5 * ci]] * d->cost[5 * ci + 4], ci++;
      while (ki < d->ncall && d->call[5 * ki + 1] == fnoff) ki++;
      uint64_t m0 = mi;
      while (mi < nmem && d->mem[9 * mi + 1] == fnoff) mi++;
      if (!self) continue; /* never ran */
      char *own;
      const char *cur = d->str + d->cost[5 * c0 + 2];
      fputc('\n', f);
      put_name(f, "ob", o->ob, &obs);
      put_name(f, "fl", cur, &fls);
      put_name(f, "fn", demangled(fns[fn_id(o, d->str + fnoff)].disp, &own), &fnn);
      for (uint64_t k = c0; k < ci; k++) {
        const uint32_t *c = d->cost + 5 * k;
        uint64_t n = d->cnt[c[0]] * c[4];
        if (!n) continue;
        if (strcmp(cur, d->str + c[2])) put_name(f, "fi", cur = d->str + c[2], &fls);
        fprintf(f, "%u %llu\n", c[3], (unsigned long long)n);
      }
      /* the bytes, as cost lines of their own with no Ir (callgrind adds the lines of one position) */
      for (uint64_t k = m0; k < mi; k++) {
        const uint32_t *c = d->mem + 9 * k;
        uint64_t n = d->cnt[c[0]];
        if (!n) continue;
        if (strcmp(cur, d->str + c[2])) put_name(f, "fi", cur = d->str + c[2], &fls);
        fprintf(f, "%u 0", c[3]);
        for (int j = 0; j < 5; j++) fprintf(f, " %llu", (unsigned long long)(n * c[4 + j]));
        fputc('\n', f);
      }
      for (uint64_t k = k0; k < ki; k++) {
        const uint32_t *c = d->call + 5 * k;
        uint64_t n = d->cnt[c[0]];
        if (!n) continue;
        if (strcmp(cur, d->str + c[2])) put_name(f, "fi", cur = d->str + c[2], &fls);
        uint32_t from = fn_id(o, d->str + c[1]), to = fn_id(o, d->str + c[4]);
        Edge *e = edge(from, to);
        /* the edge's estimate, shared among its call sites by their counts */
        uint64_t incl = e->calls ? (uint64_t)((double)e->incl * (double)n / (double)e->calls + 0.5) : 0;
        put_name(f, "cfn", demangled(fns[to].disp, &own), &fnn);
        fprintf(f, "calls=%llu 0\n%u %llu\n", (unsigned long long)n, c[3], (unsigned long long)incl);
      }
    }
  }
  fclose(f);
  pthread_mutex_unlock(&s->lock);
}

/* ---- threads ---- */

/* a thread ends: its counts join the totals */
static void thread_end(void *unused) {
  (void)unused;
  struct nfcxx_ir_state *s = st();
  pthread_mutex_lock(&s->lock);
  fold_blocks(s, pthread_self(), 1);
  pthread_mutex_unlock(&s->lock);
}

/* the calling thread's counters of each tls object, into the registry (once: copies of the wrapper can nest) */
static void thread_begin_locked(struct nfcxx_ir_state *s) {
  pthread_t self = pthread_self();
  for (Obj *o = s->objs; o; o = o->next) {
    if (o->d->storage != STORE_TLS || !o->d->tls) continue;
    int known = 0;
    for (Block *b = s->blocks; b && !known; b = b->next) known = b->o == o && pthread_equal(b->th, self);
    if (known) continue;
    Block *b = calloc(1, sizeof *b);
    if (!b) abort();
    *b = (Block){o, o->d->tls(), self, s->blocks};
    s->blocks = b;
  }
  if (!s->key_made) {
    pthread_key_create(&s->key, thread_end);
    s->key_made = 1;
  }
  pthread_setspecific(s->key, (void *)1); /* non-null: the destructor runs at the thread's exit */
}

struct start {
  void *(*fn)(void *);
  void *arg;
};

static void *trampoline(void *p) {
  struct start a = *(struct start *)p;
  free(p);
  struct nfcxx_ir_state *s = st();
  pthread_mutex_lock(&s->lock);
  thread_begin_locked(s);
  pthread_mutex_unlock(&s->lock);
  return a.fn(a.arg);
}

/* pthread_create, wrapped while a tls object is counting: the new thread registers its counters before it runs */
int pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
  typedef int (*create_fn)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
  static create_fn real;
  if (!real) real = (create_fn)dlsym(RTLD_NEXT, "pthread_create");
  if (!real) return 11; /* EAGAIN */
  struct nfcxx_ir_state *s = st();
  if (!s->any_tls || s->config < 1) return real(t, attr, fn, arg);
  struct start *a = malloc(sizeof *a);
  if (!a) return 11;
  *a = (struct start){fn, arg};
  int rc = real(t, attr, trampoline, a);
  if (rc) free(a);
  return rc;
}

/* ---- fork ---- */

static void atfork_child(void) {
  struct nfcxx_ir_state *s = st();
  pthread_mutex_init(&s->lock, NULL); /* another thread may have held it at the fork */
  pthread_t self = pthread_self();
  Block **pp = &s->blocks;
  while (*pp) { /* the other threads are gone in the child */
    Block *b = *pp;
    if (pthread_equal(b->th, self)) {
      memset(b->arr, 0, b->o->d->nseg * sizeof *b->arr);
      pp = &b->next;
    } else {
      *pp = b->next;
      free(b);
    }
  }
  for (Obj *o = s->objs; o; o = o->next) memset(o->d->cnt, 0, o->d->nseg * sizeof *o->d->cnt);
  if (s->config == 1) s->config = 2; /* a child: its own file */
}

/* ---- registration ---- */

void __nfcxx_ir_register(struct nfcxx_ir_desc *d) {
  if (d->version != 2 && d->version != 3) return;
  struct nfcxx_ir_state *s = st();
  pthread_mutex_lock(&s->lock);
  if (s->config < 0) {
    const char *p = getenv("NFCXX_PROFILE_IR");
    s->config = p && *p;
    if (s->config) {
      const char *b = getenv("NFCXX_PROFILE_IR_BYTES");
      s->bytes = b && *b && strcmp(b, "0");
      s->out_path = strdup(p);
      atexit(write_profile);
      pthread_atfork(NULL, NULL, atfork_child);
    }
  }
  if (s->config) {
    Obj *o = calloc(1, sizeof *o);
    if (!o) abort();
    Dl_info di;
    char exe[4096];
    /* a shared object's absolute path; the program's dli_fname is argv[0] or empty: /proc/self/exe */
    const char *ob = dladdr(d, &di) && di.dli_fname && di.dli_fname[0] == '/' ? di.dli_fname : NULL;
    if (!ob) {
      ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
      exe[n > 0 ? n : 0] = 0;
      ob = exe;
    }
    *o = (Obj){d, d, strdup(ob), NULL};
    /* in registration order: the file lists the objects as they were loaded */
    Obj **pp = &s->objs;
    while (*pp) pp = &(*pp)->next;
    *pp = o;
    if (d->storage == STORE_TLS && d->tls) {
      s->any_tls = 1;
      thread_begin_locked(s); /* the registering thread (the main thread, before main) */
    }
    *d->on = 1;
  }
  pthread_mutex_unlock(&s->lock);
}

/* An object is unloaded (dlclose), or the process ends: copy what the file needs, the counts and the tables. */
void __nfcxx_ir_unregister(struct nfcxx_ir_desc *d) {
  struct nfcxx_ir_state *s = st();
  pthread_mutex_lock(&s->lock);
  for (Obj *o = s->objs; o; o = o->next) {
    if (o->orig != d || o->d != d || s->written) continue;
    /* the threads' counts of this object, into its totals */
    Block **pp = &s->blocks;
    while (*pp) {
      Block *b = *pp;
      if (b->o == o) {
        for (uint64_t i = 0; i < d->nseg; i++) d->cnt[i] += b->arr[i];
        *pp = b->next;
        free(b);
      } else {
        pp = &b->next;
      }
    }
    struct nfcxx_ir_desc *c = calloc(1, sizeof *c);
    uint64_t *cnt = malloc(d->nseg * sizeof *cnt + 1);
    char *str = malloc(d->str_len + 1);
    uint32_t *cost = malloc(d->ncost * 5 * sizeof *cost + 1), *call = malloc(d->ncall * 5 * sizeof *call + 1);
    if (!c || !cnt || !str || !cost || !call) abort();
    memcpy(c, d, d->version >= 3 ? sizeof *c : offsetof(struct nfcxx_ir_desc, mem));
    if (d->version >= 3) {
      uint32_t *mem = malloc(d->nmem * 9 * sizeof *mem + 1);
      if (!mem) abort();
      memcpy(mem, d->mem, d->nmem * 9 * sizeof *mem);
      c->mem = mem;
    }
    memcpy(cnt, d->cnt, d->nseg * sizeof *cnt);
    memcpy(str, d->str, d->str_len);
    memcpy(cost, d->cost, d->ncost * 5 * sizeof *cost);
    memcpy(call, d->call, d->ncall * 5 * sizeof *call);
    c->cnt = cnt, c->str = str, c->cost = cost, c->call = call;
    c->on = NULL, c->tls = NULL;
    c->storage = STORE_GLOBAL;
    o->d = c;
  }
  pthread_mutex_unlock(&s->lock);
}
