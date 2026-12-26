/* nfcxx_ompnest.c -- num_threads(A, B, C, ...) of Path B programs (docs/notes/pathb-openmp.md). The first number is for the region,
   the others are for the regions inside, one for each level. libgomp keeps one number for each task, and a list only from
   OMP_NUM_THREADS. So the rest of the list is kept here, for each thread: all threads of a team have the same one, and a task runs in
   its own team.

   This is a member of libnfcxxld.a (scripts/pathb-ldrt.rb) of its own, as it needs libgomp. A `parallel` with a list calls
   __nfcxx_omp_parallel_list. Any other one calls __nfcxx_omp_parallel where the program has it (the reference is weak, so it does not
   bring this member in), and GOMP_parallel in a program without a list. */

extern void GOMP_parallel(void (*fn)(void *), void *data, unsigned threads, unsigned flags);
extern void GOMP_barrier(void);
extern void omp_set_num_threads(int n);
extern int omp_get_max_threads(void);

typedef struct rest { const long *at; long n; } rest;      /* at NULL: no list; n == 0: the regions inside go on with the last number */
typedef struct region { void (*fn)(void *); void *data; int first; rest inside; } region;

static __thread rest now;

static void run(void *p) {
  const region *r = (const region *)p;
  const rest was = now;
  now = r->inside;
  omp_set_num_threads(r->first);
  r->fn(r->data);
  GOMP_barrier();      /* its tasks can run here until then, and they have the list too */
  now = was;
}

/* list: the n >= 1 numbers after the first one. The caller has them until the region ends. */
void __nfcxx_omp_parallel_list(void (*fn)(void *), void *data, unsigned threads, unsigned flags, const long *list, long n) {
  region r = {fn, data, (int)list[0], {list + 1, n - 1}};
  GOMP_parallel(run, &r, threads, flags);
}

void __nfcxx_omp_parallel(void (*fn)(void *), void *data, unsigned threads, unsigned flags) {
  if (now.at == 0) GOMP_parallel(fn, data, threads, flags);
  else if (now.n > 0) __nfcxx_omp_parallel_list(fn, data, threads, flags, now.at, now.n);
  else {
    region r = {fn, data, omp_get_max_threads(), now};
    GOMP_parallel(run, &r, threads, flags);
  }
}
