/* The memory of a very large unit (included by mem_manage.c, scripts/setup-pathb.sh).

   EDG keeps the whole unit in memory until its end: the file scope and every function body, which takes 4 GB for the tests of
   eigen or Highway, and three such compilations at once are more than a 16 GB machine has. Most of it is not in use at any one time. So the
   IL regions of a large unit are allocated in chunks, and when the machine is short of memory the chunks are written to an unlinked
   file in $TMPDIR (else /tmp), and the file is mapped in their place: the kernel can then take the pages that are not in use, as it does
   with a swap file, instead of stopping the compiler. A page that is changed later is memory again (the mapping is private), and is
   written again when there are enough of those. Addresses and contents are the same, so the output is too. With enough memory
   nothing is written, and nothing is slower.

   A timer looks twice a second whether memory is short: less than a sixth of what the machine has, or the control group (a
   container), is available. It is a signal, not a thread, so nothing of the front end runs while a chunk is replaced; its handler
   only makes system calls. (Not where blocks are allocated: the lowering of the file scope changes most of the IL, and allocates little.)
   NFCXX_IL_FILE_MB=N: use chunks after N MB, and write them however much memory there is (for the tests); 0: never.

   Only Linux. Where the file cannot be made or has no space, and on a tmpfs, which is memory itself, the chunks stay. */
#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

#define NFCXX_REGION_CHUNK ((size_t)64 << 20)
#define NFCXX_REGION_CHUNKS 4096             /* 256 GB; blocks after those come from malloc */
#define NFCXX_REGION_MIN ((size_t)512 << 20) /* a unit with less than this is not worth a file */
#define NFCXX_REGION_TICK ((size_t)512 << 20) /* written in one tick at most */

static char *nfcxx_region_chunk[NFCXX_REGION_CHUNKS];
static int nfcxx_region_n;
static int nfcxx_region_mode = -1;           /* 0: no file, 1: when memory is short, 2: always */
static size_t nfcxx_region_total;            /* the bytes of the IL regions' blocks */

/* The number after key in a file of the kernel's (key "": at its start), or dflt. */
static unsigned long long nfcxx_region_num(const char *file, const char *key, unsigned long long dflt)
{
  char text[8192];
  const char *p;
  unsigned long long v = 0;
  ssize_t n;
  int fd = open(file, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return dflt;
  n = read(fd, text, sizeof text - 1);
  close(fd);
  text[n > 0 ? n : 0] = 0;
  if ((p = strstr(text, key)) == NULL) return dflt;
  for (p += strlen(key); *p == ' '; p++) ;
  if (*p < '0' || *p > '9') return dflt;     /* ("max": no limit) */
  for (; *p >= '0' && *p <= '9'; p++) v = v * 10 + (unsigned long long)(*p - '0');
  return v;
}

/* The bytes to write now: what is missing to a quarter of the memory being available, when it is less than a sixth. */
static unsigned long long nfcxx_region_short(void)
{
  unsigned long long total = nfcxx_region_num("/proc/meminfo", "MemTotal:", 0), avail = nfcxx_region_num("/proc/meminfo", "MemAvailable:", total);
  unsigned long long max = nfcxx_region_num("/sys/fs/cgroup/memory.max", "", 0);
  if (max != 0 && max >> 10 < total) {
    unsigned long long own = nfcxx_region_num("/sys/fs/cgroup/memory.stat", "anon ", 0) >> 10; /* what the group cannot give back */
    unsigned long long left = own < max >> 10 ? (max >> 10) - own : 0;
    total = max >> 10;
    if (left < avail) avail = left;
  }
  return avail < total / 6 ? (total / 4 - avail) << 10 : 0;
}

static int nfcxx_region_file_open(void)
{
  const char *dir = getenv("TMPDIR");
  char path[4096];
  size_t n;
  struct statfs fs;
  int fd;
  if (dir == NULL || dir[0] == 0) dir = "/tmp";
  if ((n = strlen(dir)) > sizeof path - 32) return -1;
  memcpy(path, dir, n);
  strcpy(path + n, "/nfcxx_il.XXXXXX");
  if ((fd = mkstemp(path)) < 0) return -1;
  unlink(path);
  if (fstatfs(fd, &fs) != 0 || (unsigned long)fs.f_type == 0x01021994ul /* tmpfs */ || (unsigned long)fs.f_type == 0x858458f6ul /* ramfs */) {
    close(fd);
    return -1;
  }
  return fd;
}

/* Write the pages of chunk i that are memory of the process (not the file's) to its place in the file, and map that, when they are
   at least `least` bytes. The bytes written, or -1 when it cannot be done: the chunk stays as it is. */
static ssize_t nfcxx_region_write(int i, size_t least)
{
  static int fd = -2, map = -1;
  static size_t page;
  static unsigned long long pages[NFCXX_REGION_CHUNK / 4096]; /* /proc/self/pagemap: 63 present, 62 swapped, 61 a page of a file */
  char *p = nfcxx_region_chunk[i];
  off_t at = (off_t)i * (off_t)NFCXX_REGION_CHUNK;
  size_t n, k, own = 0;
#define NFCXX_REGION_OWN(e) ((((e) >> 62) & 3) != 0 && !((((e) >> 63) & 1) != 0 && (((e) >> 61) & 1) != 0))
  if (fd == -2) {
    page = (size_t)sysconf(_SC_PAGESIZE);
    map = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    fd = map < 0 || page < 4096 ? -1 : nfcxx_region_file_open();
  }
  if (fd < 0) return -1;
  n = NFCXX_REGION_CHUNK / page;
  if (pread(map, pages, n * sizeof *pages, (off_t)((size_t)p / page * sizeof *pages)) != (ssize_t)(n * sizeof *pages)) return -1;
  for (k = 0; k < n; k++) own += NFCXX_REGION_OWN(pages[k]) ? page : 0;
  if (own == 0 || own < least) return 0;
  /* (a page that was never used is a hole of the file, and reads as zeros too) */
  if (ftruncate(fd, (off_t)nfcxx_region_n * (off_t)NFCXX_REGION_CHUNK) != 0) return -1;
  for (k = 0; k < n; ) {
    size_t from = k * page, to;
    if (!NFCXX_REGION_OWN(pages[k])) {
      k++;
      continue;
    }
    while (k < n && NFCXX_REGION_OWN(pages[k])) k++;
    for (to = k * page; from < to; ) {
      ssize_t w = pwrite(fd, p + from, to - from, at + (off_t)from);
      if (w <= 0) return -1;                  /* the disk is full */
      from += (size_t)w;
    }
  }
#undef NFCXX_REGION_OWN
  if (mmap(p, NFCXX_REGION_CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, at) == MAP_FAILED) {
    static const char why[] = "nfcxx: out of memory (the program's data could not be mapped)\n";
    if (write(2, why, sizeof why - 1) < 0) _exit(EXIT_FAILURE);
    _exit(EXIT_FAILURE);
  }
  return (ssize_t)own;
}

/* Write chunks, each in its turn, up to `most` bytes. */
static void nfcxx_region_sweep(size_t most, size_t least)
{
  static int turn;
  size_t sum = 0;
  int i;
  for (i = 0; i < nfcxx_region_n && sum < most && nfcxx_region_mode != 0; i++) {
    ssize_t w = nfcxx_region_write(turn = turn + 1 < nfcxx_region_n ? turn + 1 : 0, least);
    if (w < 0) nfcxx_region_mode = 0;
    else sum += (size_t)w;
  }
}

/* The next tick: in half a second, or later when the last one took long, so that they take a third of the time at most. */
static void nfcxx_region_arm(long took_ms)
{
  long ms = 500 + 2 * took_ms;
  struct itimerval once;
  memset(&once, 0, sizeof once);
  once.it_value.tv_sec = ms / 1000;
  once.it_value.tv_usec = ms % 1000 * 1000;
  (void)setitimer(ITIMER_REAL, &once, NULL);
}

static void nfcxx_region_tick(int sig)
{
  int saved = errno;
  struct timespec a, b;
  unsigned long long most = 0;
  (void)sig;
  clock_gettime(CLOCK_MONOTONIC, &a);
  if (nfcxx_region_mode == 2) most = NFCXX_REGION_TICK;
  else if (nfcxx_region_mode == 1 && nfcxx_region_total >= NFCXX_REGION_MIN) most = nfcxx_region_short();
  if (most != 0) nfcxx_region_sweep(most < NFCXX_REGION_TICK ? (size_t)most : NFCXX_REGION_TICK, NFCXX_REGION_CHUNK / 4);
  clock_gettime(CLOCK_MONOTONIC, &b);
  if (nfcxx_region_mode != 0) nfcxx_region_arm((long)(b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
  errno = saved;
}

/* A block of size bytes for an IL region, or NULL when it is to come from malloc. It is never given back. */
static void *nfcxx_region_block(int region, size_t size)
{
  static size_t left, from = NFCXX_REGION_CHUNK; /* most units are small: the first blocks come from malloc */
  static char *next;
  void *p;
  if (region == 0 || nfcxx_region_mode == 0 || size > NFCXX_REGION_CHUNK) return NULL; /* region 0: the front end's own, which it frees */
  if (nfcxx_region_mode < 0) {
    const char *e = getenv("NFCXX_IL_FILE_MB");
    nfcxx_region_mode = 1;
    if (e != NULL && e[0] != 0) {
      from = (size_t)strtoul(e, NULL, 10) << 20;
      nfcxx_region_mode = from != 0 ? 2 : 0;
      if (from == 0) return NULL;
    }
  }
  nfcxx_region_total += size;
  if (nfcxx_region_total <= from) return NULL;
  if (left < size) {
    if (nfcxx_region_n >= NFCXX_REGION_CHUNKS ||
        (p = mmap(NULL, NFCXX_REGION_CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) == MAP_FAILED)
      return NULL;
    next = (char *)p;
    left = NFCXX_REGION_CHUNK;
    nfcxx_region_chunk[nfcxx_region_n] = next;
    nfcxx_region_n++;
    if (nfcxx_region_n == 1) {
      struct sigaction act;
      memset(&act, 0, sizeof act);
      act.sa_handler = nfcxx_region_tick;
      act.sa_flags = SA_RESTART;
      if (sigaction(SIGALRM, &act, NULL) == 0) nfcxx_region_arm(0);
    }
  }
  p = next;
  next += size;
  left -= size;
  return p;
}

/* The front end has freed its own memory (a gigabyte or two, in small blocks): free keeps it, and the back end needs little of it. */
static void nfcxx_region_front_end_done(void)
{
  if (nfcxx_region_n == 0) return;
#if defined(__GLIBC__)
  malloc_trim(0);
#endif
  if (nfcxx_region_mode == 2) nfcxx_region_sweep((size_t)-1, 1);
  /* The back end's fork for the borrow checker (nfcxx_ir_back_end) shares the file: nothing in it may change from here on. */
  if (getenv("NFCXX_IR_BORROW_OUT") != NULL) nfcxx_region_mode = 0;
}
#else
static void *nfcxx_region_block(int region, size_t size)
{
  (void)region;
  (void)size;
  return NULL;
}

static void nfcxx_region_front_end_done(void) {}
#endif
