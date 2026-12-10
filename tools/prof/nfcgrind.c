/* nfcgrind: callgrind-style instruction counts per source line, from debug info, without valgrind
 * (docs/notes/nfcgrind.md).
 *
 *   nfcgrind [-o OUT] [--dump-instr] [--report=N] [--annotate] [--] PROG [ARGS...]
 *
 * PROG runs under ptrace and is single-stepped: every instruction it retires (the dynamic loader's and libc's included,
 * every thread) is counted once, as callgrind's Ir is. The address of each instruction is mapped to
 *   - its object (the ELF file of the mapping, from /proc/PID/maps),
 *   - its function (the ELF symbol table, .symtab or else .dynsym; PLT entries are named NAME@plt),
 *   - its source file and line (the DWARF line table, .debug_line, v2 to v5; or the build-id debug file under
 *     /usr/lib/debug when the object has none).
 * Calls and returns are followed on a shadow stack per thread (a call is a call instruction that pushed its return
 * address, a frame ends when the stack pointer rises above it, so longjmp and exceptions unwind it too), which gives the
 * call edges with their counts and inclusive costs.
 *
 * Output: OUT (default nfcgrind.out.PID) in callgrind's format (events: Ir; positions: line, or instr line with
 * --dump-instr), readable by callgrind_annotate and KCachegrind. --report=N prints the N most expensive functions (self and
 * inclusive) and lines to stderr; --annotate also prints the counted source lines of each readable file with context.
 *
 * --collect-from=FUNC runs PROG at full speed up to the first call of FUNC, a function of PROG's own symbol table (main,
 * say), and counts from there: the dynamic loader's start-up, most of a small program's count, is then left out. A thread
 * that runs at that point is the only one counted until it starts others.
 *
 * The exit status is PROG's (128 + the signal when a signal ended it). x86-64 Linux only. It costs a ptrace stop per
 * instruction: roughly a few hundred thousand instructions a second, so it is for small inputs, like callgrind.
 */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#if !defined(__x86_64__)
#error "nfcgrind: x86-64 Linux only"
#endif

/* ---- small helpers ---- */

static void *xrealloc(void *p, size_t n) {
  void *q = realloc(p, n ? n : 1);
  if (!q) {
    fprintf(stderr, "nfcgrind: out of memory\n");
    exit(2);
  }
  return q;
}
static void *xcalloc(size_t n, size_t s) {
  void *q = calloc(n ? n : 1, s);
  if (!q) {
    fprintf(stderr, "nfcgrind: out of memory\n");
    exit(2);
  }
  return q;
}
static char *xstrdup(const char *s) {
  char *d = strdup(s);
  if (!d) {
    fprintf(stderr, "nfcgrind: out of memory\n");
    exit(2);
  }
  return d;
}
#define GROW(arr, n, cap)                                    \
  do {                                                       \
    if ((n) >= (cap)) {                                      \
      (cap) = (cap) ? (cap) * 2 : 16;                        \
      (arr) = xrealloc((arr), (size_t)(cap) * sizeof *(arr)); \
    }                                                        \
  } while (0)

static uint64_t hash64(uint64_t x) {
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  x ^= x >> 33;
  return x;
}

/* C++ names are demangled as callgrind does it, by libstdc++'s demangler (the tool links -lstdc++). */
extern char *__cxa_demangle(const char *, char *, size_t *, int *);

/* ---- string interning: files, functions, objects each get ids for the compressed names of the output ---- */

typedef struct {
  char **names;
  uint32_t n, cap;
  uint32_t *slots; /* id + 1, 0 = empty */
  uint32_t nslots;
} Strtab;

static uint64_t strhash(const char *s) {
  uint64_t h = 1469598103934665603ULL;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
  return h;
}

static uint32_t intern(Strtab *t, const char *s) {
  if (t->n * 2 >= t->nslots) {
    uint32_t ns = t->nslots ? t->nslots * 2 : 256;
    uint32_t *sl = xcalloc(ns, sizeof *sl);
    for (uint32_t i = 0; i < t->n; i++) {
      uint64_t j = strhash(t->names[i]) & (ns - 1);
      while (sl[j]) j = (j + 1) & (ns - 1);
      sl[j] = i + 1;
    }
    free(t->slots);
    t->slots = sl;
    t->nslots = ns;
  }
  uint64_t j = strhash(s) & (t->nslots - 1);
  while (t->slots[j]) {
    if (!strcmp(t->names[t->slots[j] - 1], s)) return t->slots[j] - 1;
    j = (j + 1) & (t->nslots - 1);
  }
  GROW(t->names, t->n, t->cap);
  t->names[t->n] = xstrdup(s);
  t->slots[j] = t->n + 1;
  return t->n++;
}

static Strtab g_files, g_fns, g_objs;
static uint8_t *g_fn_plt; /* per function: a PLT entry, whose callee is the function it jumps to */
static size_t g_fn_plt_cap;

static void mark_plt(uint32_t fn) {
  if (fn >= g_fn_plt_cap) {
    size_t n = g_fn_plt_cap ? g_fn_plt_cap : 256;
    while (n <= fn) n *= 2;
    g_fn_plt = xrealloc(g_fn_plt, n);
    memset(g_fn_plt + g_fn_plt_cap, 0, n - g_fn_plt_cap);
    g_fn_plt_cap = n;
  }
  g_fn_plt[fn] = 1;
}
static int is_plt(uint32_t fn) { return fn < g_fn_plt_cap && g_fn_plt[fn]; }
static uint32_t g_unknown_file; /* "???" */

/* ---- objects: symbols and line tables of one ELF file ---- */

typedef struct {
  uint64_t addr, size; /* link-time addresses */
  uint32_t fn;         /* id in g_fns */
  int rank;            /* binding preference among aliases: global > weak > local */
} Sym;

typedef struct {
  uint64_t addr; /* link-time address */
  uint32_t file; /* id in g_files */
  uint32_t line;
  int end; /* end of a sequence: no line from here */
} Row;

typedef struct {
  char *path;
  uint32_t obj; /* id in g_objs */
  uint64_t bias;
  int loaded;
  Sym *syms;
  size_t nsyms, csyms;
  Row *rows;
  size_t nrows, crows;
  int has_lines;
} Module;

typedef struct {
  uint64_t start, end;
  Module *mod;
} Range;

static Module **g_mods;
static size_t g_nmods, g_cmods;
static Range *g_ranges;
static size_t g_nranges, g_cranges;

typedef struct {
  const uint8_t *data;
  size_t size;
} Sec;

typedef struct {
  uint8_t *map;
  size_t size;
  const Elf64_Ehdr *eh;
  const Elf64_Shdr *sh;
  const char *shstr;
} Elf;

static int elf_open(Elf *e, const char *path) {
  memset(e, 0, sizeof *e);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  struct stat st;
  if (fstat(fd, &st) < 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
    close(fd);
    return -1;
  }
  void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (m == MAP_FAILED) return -1;
  e->map = m;
  e->size = (size_t)st.st_size;
  e->eh = m;
  if (memcmp(e->eh->e_ident, ELFMAG, SELFMAG) || e->eh->e_ident[EI_CLASS] != ELFCLASS64 || e->eh->e_shoff == 0 ||
      e->eh->e_shoff + (uint64_t)e->eh->e_shnum * sizeof(Elf64_Shdr) > e->size || e->eh->e_shstrndx >= e->eh->e_shnum) {
    munmap(e->map, e->size);
    e->map = NULL;
    return -1;
  }
  e->sh = (const Elf64_Shdr *)(e->map + e->eh->e_shoff);
  e->shstr = (const char *)e->map + e->sh[e->eh->e_shstrndx].sh_offset;
  return 0;
}

static void elf_close(Elf *e) {
  if (e->map) munmap(e->map, e->size);
  e->map = NULL;
}

static const Elf64_Shdr *elf_sec(const Elf *e, const char *name) {
  for (unsigned i = 0; i < e->eh->e_shnum; i++)
    if (!strcmp(e->shstr + e->sh[i].sh_name, name)) return &e->sh[i];
  return NULL;
}

static Sec elf_data(const Elf *e, const char *name) {
  Sec s = {0, 0};
  const Elf64_Shdr *h = elf_sec(e, name);
  if (!h || h->sh_type == SHT_NOBITS || (h->sh_flags & SHF_COMPRESSED) || h->sh_offset + h->sh_size > e->size) return s;
  s.data = e->map + h->sh_offset;
  s.size = h->sh_size;
  return s;
}

static uint32_t intern_fn(const char *raw) {
  if (raw[0] == '_' && raw[1] == 'Z') {
    int st = 0;
    char *d = __cxa_demangle(raw, NULL, NULL, &st);
    if (d && st == 0) {
      uint32_t id = intern(&g_fns, d);
      free(d);
      return id;
    }
    free(d);
  }
  return intern(&g_fns, raw);
}

static void add_symtab(Module *m, const Elf *e, const char *symname, const char *strname) {
  Sec sy = elf_data(e, symname), st = elf_data(e, strname);
  if (!sy.data || !st.data) return;
  const Elf64_Sym *s = (const Elf64_Sym *)sy.data;
  size_t n = sy.size / sizeof *s;
  for (size_t i = 0; i < n; i++) {
    int type = ELF64_ST_TYPE(s[i].st_info), bind = ELF64_ST_BIND(s[i].st_info);
    if ((type != STT_FUNC && type != STT_GNU_IFUNC) || s[i].st_shndx == SHN_UNDEF || s[i].st_value == 0) continue;
    if (s[i].st_name >= st.size) continue;
    const char *name = (const char *)st.data + s[i].st_name;
    if (!*name) continue;
    GROW(m->syms, m->nsyms, m->csyms);
    Sym *y = &m->syms[m->nsyms++];
    y->addr = s[i].st_value;
    y->size = s[i].st_size;
    y->fn = intern_fn(name);
    y->rank = bind == STB_GLOBAL ? 0 : bind == STB_WEAK ? 1 : 2;
  }
}

/* NAME@plt for each PLT entry, from .rela.plt: entry i of .plt.sec (or entry i + 1 of .plt, after the resolver entry). */
static void add_plt(Module *m, const Elf *e) {
  const Elf64_Shdr *rel = elf_sec(e, ".rela.plt");
  if (!rel || rel->sh_link >= e->eh->e_shnum) return;
  const Elf64_Shdr *dsym = &e->sh[rel->sh_link];
  if (dsym->sh_link >= e->eh->e_shnum) return;
  const Elf64_Shdr *dstr = &e->sh[dsym->sh_link];
  const Elf64_Shdr *sec = elf_sec(e, ".plt.sec");
  uint64_t base, esz = 16;
  if (sec)
    base = sec->sh_addr;
  else if ((sec = elf_sec(e, ".plt")))
    base = sec->sh_addr + 16;
  else
    return;
  const Elf64_Rela *r = (const Elf64_Rela *)(e->map + rel->sh_offset);
  const Elf64_Sym *ds = (const Elf64_Sym *)(e->map + dsym->sh_offset);
  size_t nr = rel->sh_size / sizeof *r, nds = dsym->sh_size / sizeof *ds;
  for (size_t i = 0; i < nr; i++) {
    size_t si = ELF64_R_SYM(r[i].r_info);
    char buf[512];
    if (si && si < nds && ds[si].st_name < dstr->sh_size)
      snprintf(buf, sizeof buf, "%s@plt", (const char *)e->map + dstr->sh_offset + ds[si].st_name);
    else
      snprintf(buf, sizeof buf, "plt#%zu", i);
    GROW(m->syms, m->nsyms, m->csyms);
    Sym *y = &m->syms[m->nsyms++];
    y->addr = base + i * esz;
    y->size = esz;
    y->fn = intern(&g_fns, buf);
    y->rank = 0;
    mark_plt(y->fn);
  }
}

static int sym_cmp(const void *a, const void *b) {
  const Sym *x = a, *y = b;
  if (x->addr != y->addr) return x->addr < y->addr ? -1 : 1;
  if (x->rank != y->rank) return x->rank - y->rank;
  return x->size > y->size ? -1 : x->size < y->size;
}

/* ---- DWARF .debug_line ---- */

typedef struct {
  const uint8_t *p, *end;
  int bad;
} Rd;

static uint64_t rd_u(Rd *r, int n) {
  if (r->end - r->p < n) {
    r->bad = 1;
    r->p = r->end;
    return 0;
  }
  uint64_t v = 0;
  for (int i = 0; i < n; i++) v |= (uint64_t)r->p[i] << (8 * i);
  r->p += n;
  return v;
}
static uint64_t rd_uleb(Rd *r) {
  uint64_t v = 0;
  int sh = 0;
  while (r->p < r->end) {
    uint8_t b = *r->p++;
    if (sh < 64) v |= (uint64_t)(b & 0x7f) << sh;
    sh += 7;
    if (!(b & 0x80)) return v;
  }
  r->bad = 1;
  return v;
}
static int64_t rd_sleb(Rd *r) {
  int64_t v = 0;
  int sh = 0;
  uint8_t b = 0;
  while (r->p < r->end) {
    b = *r->p++;
    if (sh < 64) v |= (int64_t)(b & 0x7f) << sh;
    sh += 7;
    if (!(b & 0x80)) break;
  }
  if (sh < 64 && (b & 0x40)) v |= -((int64_t)1 << sh);
  return v;
}
static const char *rd_str(Rd *r) {
  const char *s = (const char *)r->p;
  const uint8_t *z = memchr(r->p, 0, (size_t)(r->end - r->p));
  if (!z) {
    r->bad = 1;
    r->p = r->end;
    return "";
  }
  r->p = z + 1;
  return s;
}

static const char *sec_str(Sec s, uint64_t off) {
  if (!s.data || off >= s.size || !memchr(s.data + off, 0, s.size - off)) return "";
  return (const char *)s.data + off;
}

/* One attribute of a v5 directory or file entry: a string for DW_LNCT_path, a number for DW_LNCT_directory_index. */
static void rd_form(Rd *r, uint64_t form, int off64, Sec lstr, Sec str, const char **s, uint64_t *u) {
  *s = NULL;
  *u = 0;
  switch (form) {
    case 0x08: *s = rd_str(r); break;                                   /* DW_FORM_string */
    case 0x1f: *s = sec_str(lstr, rd_u(r, off64 ? 8 : 4)); break;       /* DW_FORM_line_strp */
    case 0x0e: *s = sec_str(str, rd_u(r, off64 ? 8 : 4)); break;        /* DW_FORM_strp */
    case 0x0f: *u = rd_uleb(r); break;                                  /* DW_FORM_udata */
    case 0x0b: *u = rd_u(r, 1); break;                                  /* DW_FORM_data1 */
    case 0x05: *u = rd_u(r, 2); break;                                  /* DW_FORM_data2 */
    case 0x06: *u = rd_u(r, 4); break;                                  /* DW_FORM_data4 */
    case 0x07: *u = rd_u(r, 8); break;                                  /* DW_FORM_data8 */
    case 0x1e: rd_u(r, 8), rd_u(r, 8); break;                           /* DW_FORM_data16 (MD5) */
    case 0x09: { uint64_t n = rd_uleb(r); r->p += n <= (uint64_t)(r->end - r->p) ? n : 0; break; } /* DW_FORM_block */
    default: r->bad = 1; r->p = r->end; break;
  }
}

static uint32_t join_path(const char *dir, const char *name) {
  if (!name || !*name) return g_unknown_file;
  if (name[0] == '/' || !dir || !*dir) return intern(&g_files, name);
  char buf[4096];
  snprintf(buf, sizeof buf, "%s/%s", dir, name);
  return intern(&g_files, buf);
}

static void add_row(Module *m, uint64_t addr, uint32_t file, uint32_t line, int end) {
  GROW(m->rows, m->nrows, m->crows);
  m->rows[m->nrows++] = (Row){addr, file, line, end};
}

static void parse_line_unit(Module *m, Rd *r, Sec lstr, Sec str) {
  uint64_t unit_len = rd_u(r, 4);
  int off64 = 0;
  if (unit_len == 0xffffffffULL) {
    unit_len = rd_u(r, 8);
    off64 = 1;
  }
  if (r->bad || unit_len > (uint64_t)(r->end - r->p)) {
    r->bad = 1;
    return;
  }
  Rd u = {r->p, r->p + unit_len, 0};
  r->p += unit_len;
  int ver = (int)rd_u(&u, 2);
  if (ver < 2 || ver > 5) return;
  int addr_size = 8;
  if (ver >= 5) {
    addr_size = (int)rd_u(&u, 1);
    rd_u(&u, 1); /* segment selector size */
  }
  uint64_t hdr_len = rd_u(&u, off64 ? 8 : 4);
  if (hdr_len > (uint64_t)(u.end - u.p)) return;
  const uint8_t *prog = u.p + hdr_len;
  int min_inst = (int)rd_u(&u, 1);
  int max_ops = ver >= 4 ? (int)rd_u(&u, 1) : 1;
  int def_stmt = (int)rd_u(&u, 1);
  int line_base = (int8_t)rd_u(&u, 1);
  int line_range = (int)rd_u(&u, 1);
  int opcode_base = (int)rd_u(&u, 1);
  uint8_t std_len[256] = {0};
  for (int i = 1; i < opcode_base; i++) std_len[i] = (uint8_t)rd_u(&u, 1);
  (void)def_stmt;
  (void)max_ops;
  if (line_range == 0 || u.bad) return;

  const char **dirs = NULL;
  size_t ndirs = 0, cdirs = 0;
  uint32_t *files = NULL;
  size_t nfiles = 0, cfiles = 0;
  if (ver >= 5) {
    for (int pass = 0; pass < 2 && !u.bad; pass++) {
      int nfmt = (int)rd_u(&u, 1);
      uint64_t fmt[64][2];
      if (nfmt > 64) return;
      for (int i = 0; i < nfmt; i++) fmt[i][0] = rd_uleb(&u), fmt[i][1] = rd_uleb(&u);
      uint64_t count = rd_uleb(&u);
      for (uint64_t k = 0; k < count && !u.bad; k++) {
        const char *path = NULL;
        uint64_t dir = 0;
        for (int i = 0; i < nfmt; i++) {
          const char *s;
          uint64_t v;
          rd_form(&u, fmt[i][1], off64, lstr, str, &s, &v);
          if (fmt[i][0] == 1) path = s;                /* DW_LNCT_path */
          else if (fmt[i][0] == 2) dir = v;            /* DW_LNCT_directory_index */
        }
        if (pass == 0) {
          GROW(dirs, ndirs, cdirs);
          dirs[ndirs++] = path ? path : "";
        } else {
          GROW(files, nfiles, cfiles);
          files[nfiles++] = join_path(dir < ndirs ? dirs[dir] : NULL, path);
        }
      }
    }
  } else {
    GROW(dirs, ndirs, cdirs);
    dirs[ndirs++] = ""; /* 0: the compilation directory, which only .debug_info names */
    for (;;) {
      const char *d = rd_str(&u);
      if (u.bad || !*d) break;
      GROW(dirs, ndirs, cdirs);
      dirs[ndirs++] = d;
    }
    GROW(files, nfiles, cfiles);
    files[nfiles++] = g_unknown_file; /* file numbers start at 1 */
    for (;;) {
      const char *f = rd_str(&u);
      if (u.bad || !*f) break;
      uint64_t d = rd_uleb(&u);
      rd_uleb(&u), rd_uleb(&u);
      GROW(files, nfiles, cfiles);
      files[nfiles++] = join_path(d < ndirs ? dirs[d] : NULL, f);
    }
  }

  Rd p = {prog, u.end, 0};
  uint64_t addr = 0, file = 1, line = 1;
  m->has_lines = 1;
#define FILE_ID (file < nfiles ? files[file] : g_unknown_file)
  while (p.p < p.end && !p.bad) {
    int op = *p.p++;
    if (op >= opcode_base) {
      int adj = op - opcode_base;
      addr += (uint64_t)(adj / line_range) * min_inst;
      line += line_base + adj % line_range;
      add_row(m, addr, FILE_ID, (uint32_t)line, 0);
      continue;
    }
    switch (op) {
      case 0: { /* extended */
        uint64_t len = rd_uleb(&p);
        if (len == 0 || len > (uint64_t)(p.end - p.p)) {
          p.bad = 1;
          break;
        }
        const uint8_t *next = p.p + len;
        int eop = *p.p++;
        if (eop == 1) { /* DW_LNE_end_sequence */
          add_row(m, addr, FILE_ID, (uint32_t)line, 1);
          addr = 0, file = 1, line = 1;
        } else if (eop == 2) { /* DW_LNE_set_address */
          addr = rd_u(&p, addr_size);
        } else if (eop == 3) { /* DW_LNE_define_file */
          const char *f = rd_str(&p);
          uint64_t d = rd_uleb(&p);
          GROW(files, nfiles, cfiles);
          files[nfiles++] = join_path(d < ndirs ? dirs[d] : NULL, f);
        }
        p.p = next;
        break;
      }
      case 1: add_row(m, addr, FILE_ID, (uint32_t)line, 0); break; /* DW_LNS_copy */
      case 2: addr += rd_uleb(&p) * min_inst; break;                /* advance_pc */
      case 3: line += rd_sleb(&p); break;                           /* advance_line */
      case 4: file = rd_uleb(&p); break;                            /* set_file */
      case 5: rd_uleb(&p); break;                                   /* set_column */
      case 6: case 7: case 10: case 11: break;                      /* negate_stmt, basic_block, prologue_end, epilogue_begin */
      case 8: addr += (uint64_t)((255 - opcode_base) / line_range) * min_inst; break; /* const_add_pc */
      case 9: addr += rd_u(&p, 2); break;                           /* fixed_advance_pc */
      default:
        for (int i = 0; i < std_len[op]; i++) rd_uleb(&p);
        break;
    }
  }
#undef FILE_ID
  free(dirs);
  free(files);
}

static int row_cmp(const void *a, const void *b) {
  const Row *x = a, *y = b;
  if (x->addr != y->addr) return x->addr < y->addr ? -1 : 1;
  return y->end - x->end; /* an end before a start at the same address, so the start wins the lookup */
}

static void load_lines(Module *m, const Elf *e) {
  Sec dl = elf_data(e, ".debug_line"), ls = elf_data(e, ".debug_line_str"), st = elf_data(e, ".debug_str");
  if (!dl.data) return;
  Rd r = {dl.data, dl.data + dl.size, 0};
  while (r.p < r.end && !r.bad) parse_line_unit(m, &r, ls, st);
}

/* The separate debug file of a stripped object: /usr/lib/debug/.build-id/xx/rest.debug */
static int open_debug_file(Elf *dbg, const Elf *e) {
  Sec n = elf_data(e, ".note.gnu.build-id");
  if (!n.data || n.size < 16) return -1;
  const Elf64_Nhdr *nh = (const Elf64_Nhdr *)n.data;
  if (nh->n_type != NT_GNU_BUILD_ID || 12 + ((nh->n_namesz + 3) & ~3u) + nh->n_descsz > n.size) return -1;
  const uint8_t *id = n.data + 12 + ((nh->n_namesz + 3) & ~3u);
  char path[512];
  int k = snprintf(path, sizeof path, "/usr/lib/debug/.build-id/%02x/", id[0]);
  for (unsigned i = 1; i < nh->n_descsz && k < 480; i++) k += snprintf(path + k, sizeof path - (size_t)k, "%02x", id[i]);
  snprintf(path + k, sizeof path - (size_t)k, ".debug");
  return elf_open(dbg, path);
}

static void module_load(Module *m) {
  m->loaded = 1;
  Elf e;
  if (elf_open(&e, m->path) < 0) return;
  add_symtab(m, &e, ".symtab", ".strtab");
  add_symtab(m, &e, ".dynsym", ".dynstr");
  add_plt(m, &e);
  load_lines(m, &e);
  if (!m->has_lines) {
    Elf d;
    if (open_debug_file(&d, &e) == 0) {
      if (!elf_sec(&e, ".symtab")) add_symtab(m, &d, ".symtab", ".strtab");
      load_lines(m, &d);
      elf_close(&d);
    }
  }
  elf_close(&e);
  qsort(m->syms, m->nsyms, sizeof *m->syms, sym_cmp);
  /* aliases: keep the best name at each address */
  size_t w = 0;
  for (size_t i = 0; i < m->nsyms; i++)
    if (w == 0 || m->syms[w - 1].addr != m->syms[i].addr) m->syms[w++] = m->syms[i];
  m->nsyms = w;
  qsort(m->rows, m->nrows, sizeof *m->rows, row_cmp);
}

/* the link-time bias of a mapping: the PT_LOAD whose page holds the mapping's file offset */
static uint64_t compute_bias(const char *path, uint64_t start, uint64_t off) {
  Elf e;
  if (elf_open(&e, path) < 0) return start - off;
  uint64_t bias = start - off;
  const Elf64_Phdr *ph = (const Elf64_Phdr *)(e.map + e.eh->e_phoff);
  if (e.eh->e_phoff + (uint64_t)e.eh->e_phnum * sizeof *ph <= e.size)
    for (unsigned i = 0; i < e.eh->e_phnum; i++)
      if (ph[i].p_type == PT_LOAD && (ph[i].p_offset & ~0xfffULL) == off) {
        bias = start - (ph[i].p_vaddr & ~0xfffULL);
        break;
      }
  elf_close(&e);
  return bias;
}

static void read_maps(pid_t pid) {
  char path[64];
  snprintf(path, sizeof path, "/proc/%d/maps", (int)pid);
  FILE *f = fopen(path, "r");
  if (!f) return;
  g_nranges = 0;
  char line[4608];
  while (fgets(line, sizeof line, f)) {
    unsigned long long s, e, off;
    char perms[8];
    int pos = 0;
    if (sscanf(line, "%llx-%llx %7s %llx %*s %*s %n", &s, &e, perms, &off, &pos) < 4 || perms[2] != 'x') continue;
    char *name = line + pos;
    name[strcspn(name, "\n")] = 0;
    char *del = strstr(name, " (deleted)");
    if (del) *del = 0;
    if (!*name) name = "[anon]";
    Module *m = NULL;
    for (size_t i = 0; i < g_nmods; i++)
      if (!strcmp(g_mods[i]->path, name)) m = g_mods[i];
    if (!m) {
      m = xcalloc(1, sizeof *m);
      m->path = xstrdup(name);
      m->obj = intern(&g_objs, name);
      m->bias = name[0] == '/' ? compute_bias(name, s, off) : s;
      if (name[0] != '/') m->loaded = 1; /* [vdso], anonymous code: no file to read */
      GROW(g_mods, g_nmods, g_cmods);
      g_mods[g_nmods++] = m;
    }
    GROW(g_ranges, g_nranges, g_cranges);
    g_ranges[g_nranges++] = (Range){s, e, m};
  }
  fclose(f);
}

static Module *find_module(pid_t pid, uint64_t pc) {
  for (int pass = 0; pass < 2; pass++) {
    for (size_t i = 0; i < g_nranges; i++)
      if (pc >= g_ranges[i].start && pc < g_ranges[i].end) return g_ranges[i].mod;
    if (pass == 0) read_maps(pid);
  }
  return NULL;
}

/* ---- per-address information and counts ---- */

enum { K_OTHER, K_CALL, K_RET };

typedef struct {
  uint64_t pc; /* 0: empty slot */
  uint64_t ir;
  uint32_t obj, fn, file, line;
  uint8_t kind;
} Insn;

static Insn *g_insns;
static size_t g_ninsns, g_insn_slots;

static int classify(const uint8_t *b, size_t n) {
  size_t i = 0;
  while (i < n && (b[i] == 0x66 || b[i] == 0x67 || b[i] == 0xf2 || b[i] == 0xf3 || b[i] == 0x2e || b[i] == 0x3e ||
                   b[i] == 0x26 || b[i] == 0x36 || b[i] == 0x64 || b[i] == 0x65 || b[i] == 0xf0))
    i++;
  if (i < n && (b[i] & 0xf0) == 0x40) i++; /* REX */
  if (i >= n) return K_OTHER;
  if (b[i] == 0xe8) return K_CALL;
  if (b[i] == 0xff && i + 1 < n && ((b[i + 1] >> 3) & 7) == 2) return K_CALL;
  if (b[i] == 0xc3 || b[i] == 0xc2) return K_RET;
  return K_OTHER;
}

static void read_code(pid_t pid, uint64_t pc, uint8_t *buf, size_t n) {
  struct iovec l = {buf, n}, r = {(void *)pc, n};
  memset(buf, 0, n);
  if (process_vm_readv(pid, &l, 1, &r, 1, 0) == (ssize_t)n) return;
  for (size_t k = 0; k < n; k += 8) {
    errno = 0;
    long w = ptrace(PTRACE_PEEKTEXT, pid, (void *)(pc + k), NULL);
    if (errno) return;
    memcpy(buf + k, &w, n - k < 8 ? n - k : 8);
  }
}

static void describe(pid_t pid, Insn *in) {
  uint64_t pc = in->pc;
  uint8_t code[16];
  read_code(pid, pc, code, sizeof code);
  in->kind = (uint8_t)classify(code, sizeof code);
  in->file = g_unknown_file;
  in->line = 0;
  Module *m = find_module(pid, pc);
  char buf[128];
  if (!m) {
    in->obj = intern(&g_objs, "???");
    snprintf(buf, sizeof buf, "0x%" PRIx64, pc);
    in->fn = intern(&g_fns, buf);
    return;
  }
  if (!m->loaded) module_load(m);
  in->obj = m->obj;
  uint64_t a = pc - m->bias;
  /* the function: the last symbol at or below the address, if it covers it (or has no size) */
  size_t lo = 0, hi = m->nsyms;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (m->syms[mid].addr <= a) lo = mid + 1;
    else hi = mid;
  }
  if (lo > 0 && (m->syms[lo - 1].size == 0 || a < m->syms[lo - 1].addr + m->syms[lo - 1].size)) {
    in->fn = m->syms[lo - 1].fn;
  } else {
    const char *base = strrchr(m->path, '/');
    snprintf(buf, sizeof buf, "0x%" PRIx64 "[%s]", a, base ? base + 1 : m->path);
    in->fn = intern(&g_fns, buf);
  }
  /* the line: the last row at or below the address, unless it ends a sequence */
  lo = 0, hi = m->nrows;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (m->rows[mid].addr <= a) lo = mid + 1;
    else hi = mid;
  }
  if (lo > 0 && !m->rows[lo - 1].end) {
    in->file = m->rows[lo - 1].file;
    in->line = m->rows[lo - 1].line;
  }
}

static Insn *insn_at(pid_t pid, uint64_t pc) {
  if (g_ninsns * 2 >= g_insn_slots) {
    size_t ns = g_insn_slots ? g_insn_slots * 2 : 1 << 14;
    Insn *t = xcalloc(ns, sizeof *t);
    for (size_t i = 0; i < g_insn_slots; i++)
      if (g_insns[i].pc) {
        size_t j = hash64(g_insns[i].pc) & (ns - 1);
        while (t[j].pc) j = (j + 1) & (ns - 1);
        t[j] = g_insns[i];
      }
    free(g_insns);
    g_insns = t;
    g_insn_slots = ns;
  }
  size_t j = hash64(pc) & (g_insn_slots - 1);
  while (g_insns[j].pc) {
    if (g_insns[j].pc == pc) return &g_insns[j];
    j = (j + 1) & (g_insn_slots - 1);
  }
  g_insns[j].pc = pc;
  g_ninsns++;
  describe(pid, &g_insns[j]);
  return &g_insns[j];
}

/* ---- call edges ---- */

typedef struct {
  uint64_t call_pc; /* 0: empty */
  uint32_t callee;
  uint64_t target; /* the callee's entry address, the first time */
  uint64_t calls, incl;
} Edge;

static Edge *g_edges;
static size_t g_nedges, g_edge_slots;

static Edge *edge_at(uint64_t call_pc, uint32_t callee, uint64_t target) {
  if (g_nedges * 2 >= g_edge_slots) {
    size_t ns = g_edge_slots ? g_edge_slots * 2 : 4096;
    Edge *t = xcalloc(ns, sizeof *t);
    for (size_t i = 0; i < g_edge_slots; i++)
      if (g_edges[i].call_pc) {
        size_t j = hash64(g_edges[i].call_pc * 31 + g_edges[i].callee) & (ns - 1);
        while (t[j].call_pc) j = (j + 1) & (ns - 1);
        t[j] = g_edges[i];
      }
    free(g_edges);
    g_edges = t;
    g_edge_slots = ns;
  }
  size_t j = hash64(call_pc * 31 + callee) & (g_edge_slots - 1);
  while (g_edges[j].call_pc) {
    if (g_edges[j].call_pc == call_pc && g_edges[j].callee == callee) return &g_edges[j];
    j = (j + 1) & (g_edge_slots - 1);
  }
  g_edges[j] = (Edge){call_pc, callee, target, 0, 0};
  g_nedges++;
  return &g_edges[j];
}

/* per-function totals for the report: calls, and inclusive cost counted once per outermost active call */
static uint64_t *g_fn_calls, *g_fn_incl;
static size_t g_fn_cap;
static void fn_reserve(size_t n) {
  if (n <= g_fn_cap) return;
  size_t nc = g_fn_cap ? g_fn_cap : 256;
  while (nc < n) nc *= 2;
  g_fn_calls = xrealloc(g_fn_calls, nc * sizeof *g_fn_calls);
  g_fn_incl = xrealloc(g_fn_incl, nc * sizeof *g_fn_incl);
  memset(g_fn_calls + g_fn_cap, 0, (nc - g_fn_cap) * sizeof *g_fn_calls);
  memset(g_fn_incl + g_fn_cap, 0, (nc - g_fn_cap) * sizeof *g_fn_incl);
  g_fn_cap = nc;
}

/* ---- threads ---- */

typedef struct {
  uint64_t sp;      /* the stack pointer at the callee's entry (the return address is at sp) */
  uint64_t ir0;     /* the thread's count at the call */
  uint64_t call_pc, target;
  uint32_t target_fn; /* the function at the call's target (a PLT entry, until the jump) */
  Edge *edge;       /* NULL while a call through the PLT has not reached the function it calls */
} Frame;

typedef struct {
  pid_t tid;
  int live;
  uint64_t pc, sp; /* the instruction about to run, and the stack pointer before it */
  int have_pc;
  int skip;        /* the next stop retired nothing (a signal was delivered, or the thread just started) */
  uint64_t ir;
  Frame *stack;
  size_t depth, cdepth;
  uint32_t *active; /* per function: its frames on this thread's stack */
  size_t nactive;
} Thread;

static Thread *g_threads;
static size_t g_nthreads, g_cthreads;
static uint64_t g_total;

static Thread *thread_of(pid_t tid) {
  for (size_t i = 0; i < g_nthreads; i++)
    if (g_threads[i].tid == tid && g_threads[i].live) return &g_threads[i];
  GROW(g_threads, g_nthreads, g_cthreads);
  Thread *t = &g_threads[g_nthreads++];
  memset(t, 0, sizeof *t);
  t->tid = tid;
  t->live = 1;
  return t;
}

static uint32_t *active_of(Thread *t, uint32_t fn) {
  if (fn >= t->nactive) {
    size_t n = t->nactive ? t->nactive : 256;
    while (n <= fn) n *= 2;
    t->active = xrealloc(t->active, n * sizeof *t->active);
    memset(t->active + t->nactive, 0, (n - t->nactive) * sizeof *t->active);
    t->nactive = n;
  }
  return &t->active[fn];
}

/* the callee of a frame is known: count the call */
static void enter(Thread *t, Frame *f, uint32_t fn, uint64_t target) {
  f->edge = edge_at(f->call_pc, fn, target);
  f->edge->calls++;
  fn_reserve(g_fns.n);
  g_fn_calls[fn]++;
  ++*active_of(t, fn);
}

static void pop_frames(Thread *t, uint64_t sp) {
  while (t->depth && t->stack[t->depth - 1].sp < sp) {
    Frame *f = &t->stack[--t->depth];
    if (!f->edge) enter(t, f, f->target_fn, f->target); /* left the PLT entry without a jump to a function */
    uint64_t cost = t->ir - f->ir0;
    f->edge->incl += cost;
    uint32_t *a = active_of(t, f->edge->callee);
    if (*a && --*a == 0) g_fn_incl[f->edge->callee] += cost;
  }
}

static void unwind_all(Thread *t) { pop_frames(t, UINT64_MAX); }

/* One stop after a step: the instruction at t->pc retired, and the thread is now at pc with stack pointer sp. */
static void retire(pid_t tid, Thread *t, uint64_t pc, uint64_t sp) {
  if (t->have_pc && !t->skip) {
    Insn *in = insn_at(tid, t->pc);
    in->ir++;
    t->ir++;
    g_total++;
    if (in->kind == K_CALL && sp == t->sp - 8) {
      uint32_t fn = insn_at(tid, pc)->fn;
      GROW(t->stack, t->depth, t->cdepth);
      Frame *f = &t->stack[t->depth++];
      *f = (Frame){sp, t->ir, t->pc, pc, fn, NULL};
      if (!is_plt(fn)) enter(t, f, fn, pc);
    } else {
      pop_frames(t, sp);
      /* a call through the PLT: the callee is the function its jump lands in, at the stack pointer of the call */
      Frame *f = t->depth ? &t->stack[t->depth - 1] : NULL;
      if (f && !f->edge && sp == f->sp) {
        uint32_t fn = insn_at(tid, pc)->fn;
        if (!is_plt(fn)) enter(t, f, fn, pc);
      }
    }
  }
  t->skip = 0;
  t->pc = pc;
  t->sp = sp;
  t->have_pc = 1;
}

/* ---- output ---- */

typedef struct {
  uint32_t obj, file, fn, line;
  uint64_t pc;
  uint64_t ir;
  Edge *edge; /* non-NULL: a call record at this position */
} Item;

static int item_cmp(const void *a, const void *b) {
  const Item *x = a, *y = b;
  if (x->obj != y->obj) return x->obj < y->obj ? -1 : 1;
  if (x->fn != y->fn) return x->fn < y->fn ? -1 : 1;
  if (x->file != y->file) return x->file < y->file ? -1 : 1;
  if (x->line != y->line) return x->line < y->line ? -1 : 1;
  if (x->pc != y->pc) return x->pc < y->pc ? -1 : 1;
  return (x->edge != NULL) - (y->edge != NULL);
}

static void put_name(FILE *f, const char *key, Strtab *t, uint32_t id, uint8_t *seen) {
  if (seen[id]) {
    fprintf(f, "%s=(%u)\n", key, id + 1);
  } else {
    seen[id] = 1;
    fprintf(f, "%s=(%u) %s\n", key, id + 1, t->names[id]);
  }
}

static Insn *lookup_insn(uint64_t pc) {
  size_t j = hash64(pc) & (g_insn_slots - 1);
  while (g_insns[j].pc) {
    if (g_insns[j].pc == pc) return &g_insns[j];
    j = (j + 1) & (g_insn_slots - 1);
  }
  return NULL;
}

static void write_callgrind(const char *path, int argc, char **argv, pid_t pid, int instr) {
  FILE *f = fopen(path, "w");
  if (!f) {
    fprintf(stderr, "nfcgrind: cannot write %s: %s\n", path, strerror(errno));
    return;
  }
  size_t n = 0;
  Item *items = xcalloc(g_ninsns + g_nedges + 1, sizeof *items);
  for (size_t i = 0; i < g_insn_slots; i++)
    if (g_insns[i].pc && g_insns[i].ir) {
      Insn *in = &g_insns[i];
      items[n++] = (Item){in->obj, in->file, in->fn, in->line, instr ? in->pc : 0, in->ir, NULL};
    }
  for (size_t i = 0; i < g_edge_slots; i++)
    if (g_edges[i].call_pc) {
      Insn *in = lookup_insn(g_edges[i].call_pc);
      if (!in) continue;
      items[n++] = (Item){in->obj, in->file, in->fn, in->line, instr ? in->pc : 0, 0, &g_edges[i]};
    }
  qsort(items, n, sizeof *items, item_cmp);

  fprintf(f, "# callgrind format\nversion: 1\ncreator: nfcgrind\npid: %d\ncmd:", (int)pid);
  for (int i = 0; i < argc; i++) fprintf(f, " %s", argv[i]);
  fprintf(f, "\npart: 1\n\npositions: %s\nevents: Ir\nsummary: %" PRIu64 "\ntotals: %" PRIu64 "\n", instr ? "instr line" : "line",
          g_total, g_total);

  uint8_t *seen_obj = xcalloc(g_objs.n, 1), *seen_file = xcalloc(g_files.n, 1), *seen_fn = xcalloc(g_fns.n, 1);
  for (size_t i = 0; i < n;) {
    /* one function: a run of items with the same obj and fn */
    size_t j = i;
    while (j < n && items[j].obj == items[i].obj && items[j].fn == items[i].fn) j++;
    fputc('\n', f);
    put_name(f, "ob", &g_objs, items[i].obj, seen_obj);
    put_name(f, "fl", &g_files, items[i].file, seen_file);
    put_name(f, "fn", &g_fns, items[i].fn, seen_fn);
    uint32_t cur = items[i].file;
    for (size_t k = i; k < j; k++) {
      Item *it = &items[k];
      if (it->file != cur) {
        put_name(f, "fi", &g_files, it->file, seen_file);
        cur = it->file;
      }
      if (!it->edge) {
        uint64_t ir = it->ir;
        while (!instr && k + 1 < j && !items[k + 1].edge && items[k + 1].file == it->file && items[k + 1].line == it->line)
          ir += items[++k].ir; /* one cost line per source line */
        if (instr) fprintf(f, "0x%" PRIx64 " ", it->pc);
        fprintf(f, "%u %" PRIu64 "\n", it->line, ir);
        continue;
      }
      Edge *e = it->edge;
      Insn *t = lookup_insn(e->target);
      uint32_t tobj = t ? t->obj : it->obj, tfile = t ? t->file : g_unknown_file, tline = t ? t->line : 0;
      put_name(f, "cob", &g_objs, tobj, seen_obj);
      put_name(f, "cfi", &g_files, tfile, seen_file);
      put_name(f, "cfn", &g_fns, e->callee, seen_fn);
      if (instr)
        fprintf(f, "calls=%" PRIu64 " 0x%" PRIx64 " %u\n0x%" PRIx64 " %u %" PRIu64 "\n", e->calls, e->target, tline, it->pc,
                it->line, e->incl);
      else
        fprintf(f, "calls=%" PRIu64 " %u\n%u %" PRIu64 "\n", e->calls, tline, it->line, e->incl);
    }
    i = j;
  }
  free(seen_obj), free(seen_file), free(seen_fn), free(items);
  fclose(f);
}

typedef struct {
  uint32_t id;
  uint64_t self, incl;
} FnRow;

static int fnrow_cmp(const void *a, const void *b) {
  const FnRow *x = a, *y = b;
  if (x->self != y->self) return x->self > y->self ? -1 : 1;
  return x->id < y->id ? -1 : x->id > y->id;
}

typedef struct {
  uint32_t file, line;
  uint64_t ir;
} LineRow;

static int line_cmp_file(const void *a, const void *b) {
  const LineRow *x = a, *y = b;
  if (x->file != y->file) return x->file < y->file ? -1 : 1;
  return x->line < y->line ? -1 : x->line > y->line;
}
static int line_cmp_ir(const void *a, const void *b) {
  const LineRow *x = a, *y = b;
  if (x->ir != y->ir) return x->ir > y->ir ? -1 : 1;
  return line_cmp_file(a, b);
}

static double pct(uint64_t v) { return g_total ? 100.0 * (double)v / (double)g_total : 0; }

static void report(FILE *o, int top, int annotate) {
  fn_reserve(g_fns.n);
  FnRow *fr = xcalloc(g_fns.n, sizeof *fr);
  for (uint32_t i = 0; i < g_fns.n; i++) fr[i].id = i, fr[i].incl = g_fn_incl[i];
  size_t nl = 0;
  LineRow *lr = xcalloc(g_ninsns + 1, sizeof *lr);
  for (size_t i = 0; i < g_insn_slots; i++)
    if (g_insns[i].pc && g_insns[i].ir) {
      fr[g_insns[i].fn].self += g_insns[i].ir;
      if (g_insns[i].line) lr[nl++] = (LineRow){g_insns[i].file, g_insns[i].line, g_insns[i].ir};
    }
  /* merge the instructions of one line */
  qsort(lr, nl, sizeof *lr, line_cmp_file);
  size_t w = 0;
  for (size_t i = 0; i < nl; i++) {
    if (w && lr[w - 1].file == lr[i].file && lr[w - 1].line == lr[i].line) lr[w - 1].ir += lr[i].ir;
    else lr[w++] = lr[i];
  }
  nl = w;

  fprintf(o, "--------------------------------------------------------------------------------\n");
  fprintf(o, "Ir: %" PRIu64 " instructions retired\n\n", g_total);
  qsort(fr, g_fns.n, sizeof *fr, fnrow_cmp);
  fprintf(o, "%14s %7s %14s %10s  function\n", "self Ir", "self%", "incl Ir", "calls");
  for (uint32_t i = 0; i < g_fns.n && (int)i < top && fr[i].self; i++) {
    uint32_t id = fr[i].id;
    char incl[32];
    if (g_fn_calls[id]) snprintf(incl, sizeof incl, "%" PRIu64, fr[i].incl);
    else snprintf(incl, sizeof incl, "-");
    fprintf(o, "%14" PRIu64 " %6.2f%% %14s %10" PRIu64 "  %s\n", fr[i].self, pct(fr[i].self), incl, g_fn_calls[id],
            g_fns.names[id]);
  }
  LineRow *byir = xcalloc(nl + 1, sizeof *byir);
  memcpy(byir, lr, nl * sizeof *lr);
  qsort(byir, nl, sizeof *byir, line_cmp_ir);
  fprintf(o, "\n%14s %7s  line\n", "Ir", "%");
  for (size_t i = 0; i < nl && (int)i < top; i++)
    fprintf(o, "%14" PRIu64 " %6.2f%%  %s:%u\n", byir[i].ir, pct(byir[i].ir), g_files.names[byir[i].file], byir[i].line);
  free(byir);

  if (annotate) {
    for (size_t i = 0; i < nl;) {
      size_t j = i;
      while (j < nl && lr[j].file == lr[i].file) j++;
      const char *name = g_files.names[lr[i].file];
      FILE *src = fopen(name, "r");
      if (src) {
        uint64_t sum = 0;
        for (size_t k = i; k < j; k++) sum += lr[k].ir;
        fprintf(o, "\n-- %s (%" PRIu64 " Ir, %.2f%%)\n", name, sum, pct(sum));
        char buf[4096];
        uint32_t ln = 0, last = 0;
        size_t k = i;
        while (fgets(buf, sizeof buf, src)) {
          ln++;
          while (k < j && lr[k].line < ln) k++;
          /* show a line within 3 of a counted one */
          int near = 0;
          for (size_t q = k > i + 1 ? k - 1 : i; q < j && lr[q].line <= ln + 3; q++)
            if (lr[q].line + 3 >= ln) near = 1;
          if (!near) continue;
          if (last && ln != last + 1) fprintf(o, "%14s  -- line %u --\n", "", ln);
          last = ln;
          buf[strcspn(buf, "\n")] = 0;
          if (k < j && lr[k].line == ln) fprintf(o, "%14" PRIu64 "  %s\n", lr[k].ir, buf);
          else fprintf(o, "%14s  %s\n", ".", buf);
        }
        fclose(src);
      }
      i = j;
    }
  }
  fprintf(o, "--------------------------------------------------------------------------------\n");
  free(fr);
  free(lr);
}

/* ---- the run ---- */

/* the run-time address of FUNC in the program's own file (/proc/PID/exe), or 0 */
static uint64_t exe_symbol(pid_t pid, const char *name) {
  char link[64], path[4096];
  snprintf(link, sizeof link, "/proc/%d/exe", (int)pid);
  ssize_t n = readlink(link, path, sizeof path - 1);
  if (n <= 0) return 0;
  path[n] = 0;
  read_maps(pid);
  for (size_t i = 0; i < g_nmods; i++) {
    Module *m = g_mods[i];
    if (strcmp(m->path, path)) continue;
    if (!m->loaded) module_load(m);
    uint32_t want = intern_fn(name);
    for (size_t k = 0; k < m->nsyms; k++)
      if (m->syms[k].fn == want) return m->syms[k].addr + m->bias;
  }
  return 0;
}

static int usage(void) {
  fprintf(stderr, "usage: nfcgrind [-o OUT] [--dump-instr] [--report=N] [--annotate] [--collect-from=FUNC] [--] PROG [ARGS...]\n");
  return 2;
}

int main(int argc, char **argv) {
  const char *out = NULL;
  int instr = 0, top = 0, annotate = 0;
  const char *from = NULL;
  int a = 1;
  for (; a < argc && argv[a][0] == '-'; a++) {
    if (!strcmp(argv[a], "--")) {
      a++;
      break;
    } else if (!strcmp(argv[a], "-o") && a + 1 < argc) {
      out = argv[++a];
    } else if (!strncmp(argv[a], "--out=", 6)) {
      out = argv[a] + 6;
    } else if (!strcmp(argv[a], "--dump-instr") || !strcmp(argv[a], "--dump-instr=yes")) {
      instr = 1;
    } else if (!strncmp(argv[a], "--report=", 9)) {
      top = atoi(argv[a] + 9);
    } else if (!strcmp(argv[a], "--report")) {
      top = 20;
    } else if (!strncmp(argv[a], "--collect-from=", 15)) {
      from = argv[a] + 15;
    } else if (!strcmp(argv[a], "--annotate")) {
      annotate = 1;
      if (!top) top = 20;
    } else {
      return usage();
    }
  }
  if (a >= argc) return usage();
  g_unknown_file = intern(&g_files, "???");

  pid_t pid = fork();
  if (pid < 0) {
    perror("nfcgrind: fork");
    return 2;
  }
  if (pid == 0) {
    if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) < 0) _exit(127);
    execvp(argv[a], argv + a);
    fprintf(stderr, "nfcgrind: cannot run %s: %s\n", argv[a], strerror(errno));
    _exit(127);
  }
  int st;
  if (waitpid(pid, &st, 0) < 0 || !WIFSTOPPED(st)) {
    fprintf(stderr, "nfcgrind: %s did not start\n", argv[a]);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 2;
  }
  ptrace(PTRACE_SETOPTIONS, pid, NULL,
         (void *)(long)(PTRACE_O_TRACECLONE | PTRACE_O_TRACEEXEC | PTRACE_O_TRACEEXIT | PTRACE_O_EXITKILL));
  struct user_regs_struct regs;
  ptrace(PTRACE_GETREGS, pid, NULL, &regs);
  Thread *t0 = thread_of(pid);
  t0->pc = regs.rip, t0->sp = regs.rsp, t0->have_pc = 1;
  read_maps(pid);

  /* --collect-from: a breakpoint at FUNC; until it is hit, the program runs (PTRACE_CONT) and nothing is counted */
  uint64_t bp = 0;
  long bp_word = 0;
  if (from) {
    bp = exe_symbol(pid, from);
    if (!bp) {
      fprintf(stderr, "nfcgrind: no function %s in %s\n", from, argv[a]);
      kill(pid, SIGKILL);
      return 2;
    }
    errno = 0;
    bp_word = ptrace(PTRACE_PEEKTEXT, pid, (void *)bp, NULL);
    if (errno || ptrace(PTRACE_POKETEXT, pid, (void *)bp, (void *)((bp_word & ~0xffL) | 0xcc)) < 0) {
      fprintf(stderr, "nfcgrind: cannot set a breakpoint at %s: %s\n", from, strerror(errno));
      kill(pid, SIGKILL);
      return 2;
    }
  }

  int status = 0;
  pid_t stepping = pid;
  int sig = 0;
  for (;;) {
    if (stepping > 0 && ptrace(bp ? PTRACE_CONT : PTRACE_SINGLESTEP, stepping, NULL, (void *)(long)sig) < 0 && errno != ESRCH)
      fprintf(stderr, "nfcgrind: step %d: %s\n", (int)stepping, strerror(errno));
    sig = 0;
    stepping = 0;
    pid_t tid = waitpid(-1, &st, __WALL);
    if (tid < 0) {
      if (errno == EINTR) continue;
      break; /* no children left */
    }
    if (bp && !WIFEXITED(st) && !WIFSIGNALED(st) && WIFSTOPPED(st)) {
      /* not counting yet: pass signals on, and wait for the breakpoint */
      int s0 = WSTOPSIG(st);
      Thread *tw = thread_of(tid);
      if (s0 == SIGTRAP && !(st >> 16) && ptrace(PTRACE_GETREGS, tid, NULL, &regs) == 0 && regs.rip == bp + 1) {
        ptrace(PTRACE_POKETEXT, tid, (void *)bp, (void *)bp_word);
        regs.rip = bp;
        ptrace(PTRACE_SETREGS, tid, NULL, &regs);
        bp = 0;
        for (size_t i = 0; i < g_nthreads; i++) g_threads[i].have_pc = 0; /* the others start at their next stop */
        tw->pc = regs.rip, tw->sp = regs.rsp, tw->have_pc = 1, tw->skip = 0;
      } else if (s0 != SIGTRAP && s0 != SIGSTOP) {
        sig = s0;
      }
      stepping = tid;
      continue;
    }
    if (WIFEXITED(st) || WIFSIGNALED(st)) {
      for (size_t i = 0; i < g_nthreads; i++)
        if (g_threads[i].tid == tid && g_threads[i].live) {
          unwind_all(&g_threads[i]);
          g_threads[i].live = 0;
        }
      if (tid == pid) status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
      continue;
    }
    if (!WIFSTOPPED(st)) continue;
    Thread *t = thread_of(tid);
    int s = WSTOPSIG(st), ev = st >> 16;
    if (ev) {
      if (ev == PTRACE_EVENT_EXIT) {
        /* the exit (or exit_group) syscall retired; count it, then let the thread go */
        if (t->have_pc && !t->skip) {
          Insn *in = insn_at(tid, t->pc);
          in->ir++;
          t->ir++;
          g_total++;
        }
        unwind_all(t);
        t->have_pc = 0;
        ptrace(PTRACE_CONT, tid, NULL, NULL);
        continue;
      }
      if (ev == PTRACE_EVENT_EXEC) {
        /* a new program: forget the old one's mappings (the counts stay) */
        g_nranges = 0;
        unwind_all(t);
        ptrace(PTRACE_GETREGS, tid, NULL, &regs);
        t->pc = regs.rip, t->sp = regs.rsp, t->have_pc = 1, t->skip = 0;
        read_maps(tid);
      }
      /* PTRACE_EVENT_CLONE: the new thread reports its own stop */
      stepping = tid;
      continue;
    }
    if (ptrace(PTRACE_GETREGS, tid, NULL, &regs) < 0) {
      stepping = tid;
      continue;
    }
    if (s == SIGTRAP) {
      retire(tid, t, regs.rip, regs.rsp);
    } else if (s == SIGSTOP && !t->have_pc) {
      /* a new thread's first stop */
      t->pc = regs.rip, t->sp = regs.rsp, t->have_pc = 1;
    } else {
      /* a signal for the program: deliver it; the next stop is at the handler, with nothing retired */
      sig = s;
      t->skip = 1;
      t->pc = regs.rip, t->sp = regs.rsp, t->have_pc = 1;
    }
    stepping = tid;
  }

  char defname[64];
  if (!out) {
    snprintf(defname, sizeof defname, "nfcgrind.out.%d", (int)pid);
    out = defname;
  }
  write_callgrind(out, argc - a, argv + a, pid, instr);
  if (top) report(stderr, top, annotate);
  else fprintf(stderr, "nfcgrind: %" PRIu64 " instructions, written to %s\n", g_total, out);
  return status;
}
