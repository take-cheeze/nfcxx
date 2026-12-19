/* The runtime's references, classes and objects, exceptions, calls through values, closures, globals and constants
 * (phprt.h; the semantics are PHP 8.3's, Zend/zend_objects.c, zend_object_handlers.c, zend_exceptions.c,
 * zend_closures.c). Objects are never freed (a handle number is never reused, unlike php's). */
#define _GNU_SOURCE
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <time.h>
#include "../../common/nfc_rc.h"
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <sys/stat.h>

#include "phprt_int.h"

int phprt_line;
int phprt_keep_ref; /* $x = &f(): set just before the call; a function &f() returns a reference when it reads 1 */
int phprt_caller_line;
const char *phprt_file = "";
int phprt_strict;
PClass *phprt_scope; /* the class of the code that calls a builtin taking a callback (visibility of [$this, 'm']) */
const PClass *phprt_closure_class;

static PArr *classes;   /* lowercased name -> PHP_PTR to PClass */
static PArr *functions; /* lowercased name -> PHP_PTR to PCall template */
static PArr *constants;
PArr *phprt_all_functions(void) { return functions; }
PArr *phprt_all_constants(void) { return constants; }
static PArr *globals;   /* the global variables: name -> REFERENCE */
static PArr *cur_symtab; /* the variables of the code being included: name -> REFERENCE (globals at the top) */
static int64_t next_obj_id;

static PClass *builtin_class(const char *name, const char *parent, int flags);
static void init_generator_class(void);
static int resolve_callable_x(PCall *c, const PV *v0, PClass *scope, int err);
int resolve_callable_quiet(PCall *c, const PV *v0, PClass *scope);
static void init_builtins(void);

/* ---------------------------------------------------------------- references */

static PRef *make_ref_at(PV *place) {
  if (place->tag == PHP_REFERENCE) return ref_of(place);
  PRef *r = xalloc(sizeof *r);
  r->rc = 1;
  r->val = *place;
  if (r->val.tag == PHP_UNDEF) set_null(&r->val);
  place->tag = PHP_REFERENCE;
  place->pad = 0;
  place->v = (int64_t)(intptr_t)r;
  return r;
}


/* A holder of the array A going away: the last one gives up what its elements hold, the references among them
 * included (zend_array_destroy), so that a copy made of an array sharing such a reference no longer sees it held by
 * the dead one (arr_copy) */
static void drop_arr(PArr *a, int depth) {
  if (nfc_rc_shared(&a->rc)) {
    nfc_rc_release(&a->rc);
    return;
  }
  if (a->rc != 1 || depth > 64) return;
  a->rc = 0;
  for (int64_t e = 0; e < a->n; e++) {
    PV *x = &a->vals[e];
    if (x->tag == PHP_REFERENCE) {
      nfc_rc_release(&ref_of(x)->rc);
    } else if (x->tag == PHP_ARRAY) {
      drop_arr(arr(x), depth + 1);
    }
  }
}

void phprt_release(PV *slot) {
  if (slot->tag == PHP_REFERENCE) {
    nfc_rc_release(&ref_of(slot)->rc);
  } else if (slot->tag == PHP_ARRAY) {
    drop_arr(arr(slot), 0);
  }
  memset(slot, 0, sizeof *slot);
}


int phprt_args_owned;

void phprt_frame_release(PV *frame, int n) {
  for (int i = 0; i < n; i++)
    if (frame[i].tag == PHP_REFERENCE || frame[i].tag == PHP_ARRAY) phprt_release(&frame[i]);
}

void phprt_assign_ref(PV *dst, PV *src) {
  if (dst == src) return;
  PRef *r = make_ref_at(src);
  if (dst->tag == PHP_REFERENCE && ref_of(dst) == r) return;
  phprt_release(dst);
  nfc_rc_retain(&r->rc);
  dst->tag = PHP_REFERENCE;
  dst->pad = 0;
  dst->v = (int64_t)(intptr_t)r;
}

/* A raw copy (a reference stays one) */
void phprt_copy_ref(PV *dst, const PV *src) {
  if (src->tag == PHP_REFERENCE) {
    nfc_rc_retain(&ref_of(src)->rc);
    *dst = *src;
  } else {
    *dst = pv_copy(src);
  }
}

/* $x = &f(): bound to the reference a function &f() returned, else assigned its value (php's notice "Only variables
 * should be assigned by reference" is not printed) */
void phprt_assign_ref_or_value(PV *dst, PV *src) {
  if (src->tag == PHP_REFERENCE) phprt_assign_ref(dst, src);
  else phprt_assign(dst, src);
}

void phprt_make_ref(PV *slot, PV *target) {
  PRef *r = make_ref_at(target);
  nfc_rc_retain(&r->rc);
  slot->tag = PHP_REFERENCE;
  slot->pad = 0;
  slot->v = (int64_t)(intptr_t)r;
}

void phprt_bind_param(PV *dst, PV *arg) {
  if (arg->tag == PHP_REFERENCE) {
    phprt_release(dst);
    nfc_rc_retain(&ref_of(arg)->rc);
    *dst = *arg;
  } else {
    phprt_assign(dst, arg);
  }
}

static PArr *globals_table(void) {
  if (!globals) globals = new_arr(64);
  return globals;
}

/* The entry NAME of the symbol table T (made a reference box), created undefined. */
static PV *symtab_entry(PArr *t, const char *name) {
  int64_t e = arr_find_cstr(t, name);
  PV *slot = e >= 0 ? &t->vals[e] : arr_set_cstr(t, name);
  if (e < 0) memset(slot, 0, sizeof *slot);
  make_ref_at(slot);
  return slot;
}

void phprt_global_var(const char *name, PV *place) {
  if (!cur_symtab) cur_symtab = globals_table();
  phprt_assign_ref(place, symtab_entry(cur_symtab, name));
}

void phprt_bind_global(PV *dst, const char *name) { phprt_assign_ref(dst, symtab_entry(globals_table(), name)); }

void phprt_symtab_add(PV *table, const char *name, PV *place) {
  PV *t = W(table);
  if (t->tag != PHP_ARRAY) phprt_new_array(t);
  PV *slot = arr_set_cstr(arr(t), name);
  memset(slot, 0, sizeof *slot);
  int unset = W(place)->tag == PHP_UNDEF;
  phprt_assign_ref(slot, place); /* the table's entry is the variable itself */
  if (unset) ref_of(place)->val.tag = PHP_UNDEF; /* still not set (compact, extract, get_defined_vars see it) */
}

static PArr *table_of(PV *table) {
  if (!table) return phprt_cur_symtab();
  PV *t = W(table);
  if (t->tag != PHP_ARRAY) phprt_new_array(t);
  return arr(t);
}

void phprt_symtab_get(PV *dst, PV *table, const PV *name, int quiet) {
  PArr *t = table_of(table);
  PStr *k = to_str(deref(name));
  int64_t e = arr_find_cstr(t, k->s);
  if (e < 0 || W(&t->vals[e])->tag == PHP_UNDEF) {
    if (!quiet) warnf("Undefined variable $%s", k->s);
    set_null(W(dst));
    return;
  }
  phprt_copy(dst, deref(&t->vals[e]));
}

static void compact_name(PArr *out, PArr *t, const PV *v0, int depth) {
  const PV *v = deref(v0);
  if (v->tag == PHP_ARRAY) {
    if (depth > 64) return;
    PArr *a = arr(v);
    for (int64_t e = 0; e < a->n; e++)
      if (a->vals[e].tag != PHP_UNDEF) compact_name(out, t, &a->vals[e], depth + 1);
    return;
  }
  PStr *k = to_str(v);
  int64_t e = arr_find_cstr(t, k->s);
  if (e < 0 || W(&t->vals[e])->tag == PHP_UNDEF) {
    warnf("compact(): Undefined variable $%s", k->s);
    return;
  }
  *arr_set_cstr(out, k->s) = pv_copy(deref(&t->vals[e]));
}

/* compact('a', ['b', 'c']): an array of the variables named */
void phprt_compact(PV *dst, PV *table, PV *args, int nargs) {
  PArr *t = table_of(table), *out = new_arr(nargs + 1);
  for (int i = 0; i < nargs; i++) compact_name(out, t, &args[i], 0);
  set_parr(W(dst), out);
}

static int valid_var_name(const PStr *k) {
  if (!k->len) return 0;
  unsigned char c = (unsigned char)k->s[0];
  if (!(c == '_' || isalpha(c) || c >= 0x80)) return 0;
  for (int64_t i = 1; i < k->len; i++) {
    c = (unsigned char)k->s[i];
    if (!(c == '_' || isalnum(c) || c >= 0x80)) return 0;
  }
  return 1;
}

/* extract($array, $flags = EXTR_OVERWRITE, $prefix = ""): EXTR_OVERWRITE, EXTR_SKIP, EXTR_PREFIX_SAME,
 * EXTR_PREFIX_ALL, EXTR_IF_EXISTS and EXTR_REFS; the number of variables set */
void phprt_extract(PV *dst, PV *table, PV *args, int nargs) {
  if (nargs < 1) phprt_fatal("ArgumentCountError", "extract() expects at least 1 argument, 0 given");
  PV *src = &args[0];
  const PV *a0 = deref(src);
  if (a0->tag != PHP_ARRAY)
    fatalf("TypeError", "extract(): Argument #1 ($array) must be of type array, %s given", type_name(a0));
  int64_t flags = nargs > 1 ? get_long(deref(&args[1])) : 0;
  int refs = (flags & 256) != 0;
  flags &= 255;
  PStr *prefix = nargs > 2 ? to_str(deref(&args[2])) : NULL;
  if ((flags == 2 || flags == 3) && nargs < 3) phprt_fatal("ArgumentCountError", "extract(): Argument #3 ($prefix) is required when using this extract type");
  PArr *t = table_of(table), *a = arr(a0);
  int64_t count = 0;
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    PStr *k = a->keys[e].tag == PHP_STRING ? str(&a->keys[e]) : NULL;
    int64_t f = k ? arr_find_cstr(t, k->s) : -1;
    int exists = f >= 0 && W(&t->vals[f])->tag != PHP_UNDEF;
    PStr *name = k;
    switch (flags) {
      case 1: if (exists) continue; break;                 /* EXTR_SKIP */
      case 2: if (exists) name = NULL; break;              /* EXTR_PREFIX_SAME */
      case 3: name = NULL; break;                          /* EXTR_PREFIX_ALL */
      case 6: if (!exists) continue; break;                /* EXTR_IF_EXISTS */
      default: break;
    }
    if (!name && (flags == 2 || flags == 3)) {
      PStr *ks = to_str(&a->keys[e]);
      Buf b = {0};
      buf_put(&b, prefix->s, prefix->len);
      buf_puts(&b, "_");
      buf_put(&b, ks->s, ks->len);
      name = buf_str(&b);
    }
    if (!name || !valid_var_name(name) || !strcmp(name->s, "this")) continue;
    PV *slot = symtab_entry(t, name->s);
    if (refs) {
      PArr *w = separate(W(src));
      phprt_assign_ref(slot, &w->vals[e]);
      a = w;
    } else {
      phprt_assign(slot, deref(&a->vals[e]));
    }
    count++;
  }
  set_long(W(dst), count);
}

/* get_defined_vars(): the variables that are set, by name */
void phprt_get_defined_vars(PV *dst, PV *table, PV *args, int nargs) {
  (void)args, (void)nargs;
  PArr *t = table_of(table), *out = new_arr(t->n + 1);
  for (int64_t e = 0; e < t->n; e++) {
    if (W(&t->vals[e])->tag == PHP_UNDEF) continue;
    *arr_lookup_w(out, &t->keys[e]) = pv_copy(&t->vals[e]);
  }
  set_parr(W(dst), out);
}

PV *phprt_symtab_place(PV *table, const PV *name) {
  PStr *k = to_str(deref(name));
  return W(symtab_entry(table_of(table), k->s));
}

/* unset($$name): the variable is undefined (its slot, which the function's own variable shares, is emptied) */
void phprt_symtab_unset(PV *table, const PV *name) {
  PStr *k = to_str(deref(name));
  PArr *t = table_of(table);
  int64_t e = arr_find_cstr(t, k->s);
  if (e < 0) return;
  PV *slot = &t->vals[e];
  if (slot->tag == PHP_REFERENCE) memset(&ref_of(slot)->val, 0, sizeof(PV));
  else memset(slot, 0, sizeof *slot);
}

PV *phprt_global_place(const PV *key) {
  PStr *k = to_str(deref(key));
  return W(symtab_entry(globals_table(), k->s));
}

/* unset($GLOBALS['x']): the global x is unset; the code of the top level, whose variables are those globals, sees it */
void phprt_unset_global(const PV *key) {
  PStr *k = to_str(deref(key));
  PArr *g = globals_table();
  int64_t e = arr_find_cstr(g, k->s);
  if (e < 0) return;
  PV *slot = &g->vals[e];
  if (slot->tag == PHP_REFERENCE) memset(&ref_of(slot)->val, 0, sizeof(PV));
  else memset(slot, 0, sizeof *slot);
}

void phprt_globals_copy(PV *dst) {
  PArr *g = globals_table(), *a = new_arr(g->n + 1);
  for (int64_t e = 0; e < g->n; e++) {
    const PV *v = deref(&g->vals[e]);
    if (v->tag == PHP_UNDEF || g->vals[e].tag == PHP_UNDEF) continue;
    *arr_lookup_w(a, &g->keys[e]) = pv_copy(v);
  }
  set_parr(W(dst), a);
}

/* The current symbol table as an array value (get_defined_vars, compact, extract at the top level). */
PArr *phprt_cur_symtab(void) {
  if (!cur_symtab) cur_symtab = globals_table();
  return cur_symtab;
}

/* ---------------------------------------------------------------- files and include */

static PArr *files;    /* path -> PHP_PTR to the file's PFn */
static PArr *included; /* path -> true */

void phprt_reg_file(const char *path, PFn fn) {
  if (!files) files = new_arr(64);
  set_ptr(arr_set_cstr(files, path), (void *)fn);
}

/* A program run elsewhere than where it was built (PHPFE_ROOT=DIR): the program keeps the paths of the build, its
 * compiled files' (__FILE__, __DIR__ and the paths built from them, Composer's class maps among them), and the file
 * system calls take them with the build's root (the directory the compiled files have in common) replaced by DIR.
 * What the file system gives back (realpath, getcwd, glob) has DIR replaced by the build's root, so the program sees
 * one tree, the build's, wherever it runs. */
static int fs_ready;
static char fs_old[PATH_MAX], fs_new[PATH_MAX];
static size_t fs_old_len, fs_new_len;

/* The build's root: the directory the compiled files have in common, into fs_old; 0 when it is only "/". */
static int fs_build_root(void) {
  size_t n = 0;
  int first = 1;
  for (int64_t i = 0; files && i < files->n; i++) {
    PStr *k = files->keys[i].tag == PHP_STRING ? str(&files->keys[i]) : NULL;
    if (!k || k->len == 0 || k->s[0] != '/') continue;
    if (first) {
      n = (size_t)k->len < sizeof fs_old - 1 ? (size_t)k->len : sizeof fs_old - 1;
      memcpy(fs_old, k->s, n);
      first = 0;
    } else {
      size_t j = 0;
      while (j < n && j < (size_t)k->len && fs_old[j] == k->s[j]) j++;
      n = j;
    }
  }
  while (n > 0 && fs_old[n - 1] != '/') n--; /* a whole directory: up to its last '/' */
  if (n > 0) n--;                             /* without that '/' */
  fs_old[n] = 0;
  return n > 0;
}

static void fs_init(void) {
  fs_ready = 1;
  const char *to = getenv("PHPFE_ROOT");
  if (!to || !*to) return;
  if (!realpath(to, fs_new)) {
    fprintf(stderr, "PHPFE_ROOT=%s: %s\n", to, strerror(errno));
    return;
  }
  if (!fs_build_root()) {
    fprintf(stderr, "PHPFE_ROOT: the compiled files have no common directory but /: ignored\n");
    return;
  }
  fs_old_len = strlen(fs_old);
  fs_new_len = strlen(fs_new);
  while (fs_new_len > 1 && fs_new[fs_new_len - 1] == '/') fs_new[--fs_new_len] = 0;
}

/* PREFIX is a whole leading directory of P (P itself or P/...). */
static int fs_under(const char *p, const char *prefix, size_t len) {
  return strncmp(p, prefix, len) == 0 && (p[len] == 0 || p[len] == '/');
}

const char *phprt_fs(const char *p) {
  if (!fs_ready) fs_init();
  if (!fs_new_len || !p || !fs_under(p, fs_old, fs_old_len)) return p;
  static char bufs[4][PATH_MAX * 2];
  static int k;
  char *b = bufs[k++ & 3];
  snprintf(b, sizeof bufs[0], "%s%s", fs_new, p + fs_old_len);
  return b;
}

void phprt_fs_back(char *buf, size_t size) {
  if (!fs_ready) fs_init();
  if (!fs_new_len || !fs_under(buf, fs_new, fs_new_len)) return;
  char tmp[PATH_MAX * 2];
  snprintf(tmp, sizeof tmp, "%s%s", fs_old, buf + fs_new_len);
  snprintf(buf, size, "%s", tmp);
}

void phprt_fs_check(const char *entry) {
  struct stat st;
  if (!fs_ready) fs_init();
  if (fs_new_len || !entry || entry[0] != '/' || stat(entry, &st) == 0) return;
  if (fs_build_root())
    fprintf(stderr, "note: %s is not where the program was built; with the build's tree moved, run it with "
                    "PHPFE_ROOT set to the new place of %s\n", entry, fs_old);
}

char *phprt_getcwd(char *buf, size_t size) {
  if (!getcwd(buf, size)) return NULL;
  phprt_fs_back(buf, size);
  return buf;
}

/* PATH made absolute against DIR and normalized (no ., .. or //), without the file system. */
static PStr *norm_path(const char *path, const char *dir) {
  Buf b = {0};
  if (path[0] != '/') {
    buf_puts(&b, dir);
    buf_puts(&b, "/");
  }
  buf_puts(&b, path);
  PStr *in = buf_str(&b);
  char *out = xalloc((size_t)in->len + 2);
  int64_t n = 0;
  const char *p = in->s;
  while (*p) {
    while (*p == '/') p++;
    if (!*p) break;
    const char *e = p;
    while (*e && *e != '/') e++;
    int64_t len = e - p;
    if (len == 1 && p[0] == '.') {
    } else if (len == 2 && p[0] == '.' && p[1] == '.') {
      while (n > 0 && out[n - 1] != '/') n--;
      if (n > 0) n--;
    } else {
      out[n++] = '/';
      memcpy(out + n, p, (size_t)len);
      n += len;
    }
    p = e;
  }
  if (n == 0) out[n++] = '/';
  PStr *r = new_str(out, n);
  free(out);
  return r;
}

static const char *dir_of(const char *file, char *buf, size_t size) {
  snprintf(buf, size, "%s", file);
  char *sl = strrchr(buf, '/');
  if (sl == buf) sl[1] = 0;
  else if (sl) *sl = 0;
  else snprintf(buf, size, ".");
  return buf;
}

static PFn find_file(const char *path, PStr **found) {
  char cwd[4096], dir[4096];
  const char *bases[2];
  int nb = 0;
  if (!phprt_getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, "/");
  /* PHP: a path with ./ or ../ is relative to the working directory; another relative one is looked for in the
   * include_path (.) and then in the including file's directory */
  bases[nb++] = cwd;
  if (path[0] != '/' && strncmp(path, "./", 2) != 0 && strncmp(path, "../", 3) != 0)
    bases[nb++] = dir_of(phprt_file, dir, sizeof dir);
  for (int i = 0; i < nb; i++) {
    PStr *p = norm_path(path, bases[i]);
    int64_t e = files ? arr_find_cstr(files, p->s) : -1;
    if (e >= 0) {
      *found = p;
      return (PFn)ptr_of(&files->vals[e]);
    }
  }
  /* through the file system: a path through a symbolic link (Composer's path repositories link the package into
   * vendor/) or whose ".." follows one, by its real path, which the build registered and php's __FILE__ names */
  if (!files) return NULL;
  for (int i = 0; i < nb; i++) {
    char joined[8192], real[PATH_MAX];
    if (path[0] == '/') snprintf(joined, sizeof joined, "%s", path);
    else snprintf(joined, sizeof joined, "%s/%s", bases[i], path);
    if (!realpath(phprt_fs(joined), real)) continue;
    phprt_fs_back(real, sizeof real);
    int64_t e = arr_find_cstr(files, real);
    if (e >= 0) {
      *found = cstr(real);
      return (PFn)ptr_of(&files->vals[e]);
    }
  }
  return NULL;
}

static const char *include_word(int kind) {
  static const char *w[] = {"include", "include_once", "require", "require_once"};
  return w[kind & 3];
}

/* A file that is not one of the compiled ones but has no PHP code (no "<?") is its text: include prints it, as php
 * does (Symfony's error page includes its images this way). 1 when PATH is such a file. */
static int include_text(const char *path) {
  char cwd[4096], dir[4096];
  const char *bases[2];
  int nb = 0;
  if (!phprt_getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, "/");
  bases[nb++] = cwd;
  if (path[0] != '/' && strncmp(path, "./", 2) != 0 && strncmp(path, "../", 3) != 0)
    bases[nb++] = dir_of(phprt_file, dir, sizeof dir);
  for (int i = 0; i < nb; i++) {
    PStr *p = norm_path(path, bases[i]);
    FILE *f = fopen(phprt_fs(p->s), "rb");
    if (!f) continue;
    Buf b = {0};
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) buf_put(&b, chunk, (int64_t)n);
    int is_dir = ferror(f);
    fclose(f);
    if (is_dir || (b.n >= 2 && memmem(b.p, (size_t)b.n, "<?", 2))) {
      free(b.p);
      return 0;
    }
    phprt_out(b.p, b.n);
    free(b.p);
    return 1;
  }
  return 0;
}

void phprt_include(PV *dst, const PV *pathv, int kind, PV *symtab, PObj *self, PClass *scope) {
  PStr *path = to_str(deref(pathv));
  PStr *found = NULL;
  PFn fn = path->len ? find_file(path->s, &found) : NULL;
  if (!fn && path->len && include_text(path->s)) {
    set_long(W(dst), 1);
    return;
  }
  if (!fn) {
    if (path->len == 0) warnf("%s(): Filename cannot be empty", include_word(kind));
    else warnf("%s(%s): Failed to open stream: No such file or directory", include_word(kind), path->s);
    if (kind >= PHPRT_REQUIRE) {
      char msg[4300];
      snprintf(msg, sizeof msg, "Failed opening required '%s' (include_path='.:/usr/share/php')", path->s);
      phprt_fatal("Error", msg);
    }
    warnf("%s(): Failed opening '%s' for inclusion (include_path='.:/usr/share/php')", include_word(kind), path->s);
    set_bool(W(dst), 0);
    return;
  }
  if (kind & 1) {
    if (!included) included = new_arr(64);
    if (arr_find_cstr(included, found->s) >= 0) {
      set_bool(W(dst), 1);
      return;
    }
  }
  if (!included) included = new_arr(64);
  set_bool(arr_set_cstr(included, found->s), 1);
  PArr *save_tab = cur_symtab;
  const char *save_file = phprt_file;
  int save_line = phprt_line, save_strict = phprt_strict;
  if (symtab) {
    PV *t = W(symtab);
    if (t->tag != PHP_ARRAY) phprt_new_array(t);
    cur_symtab = arr(t);
  } else if (!cur_symtab) {
    cur_symtab = globals_table();
  }
  PV r = {0};
  memset(&r, 0, sizeof r);
  fn(&r, NULL, 0, self, scope);
  cur_symtab = save_tab;
  phprt_file = save_file;
  phprt_line = save_line;
  phprt_strict = save_strict;
  *W(dst) = r; /* a file that ends without return gives 1 (the file's code sets it) */
}

/* The global variables PHP's CLI fills: $argv, $argc, $_SERVER, $_ENV and the empty request arrays. */
void phprt_init_globals(int argc, char **argv, const char *script) {
  extern char **environ;
  PArr *g = globals_table();
  {
    /* PHP_BINARY: the program itself, which stands in for the php that would run it */
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    PV b = {0};
    set_pstr(&b, n > 0 ? new_str(exe, n) : cstr(""));
    phprt_define("PHP_BINARY", &b);
  }
  PArr *av = new_arr(argc + 1);
  set_pstr(arr_append(av), cstr(script));
  for (int i = 1; i < argc; i++) set_pstr(arr_append(av), cstr(argv[i]));
  PArr *env = new_arr(64), *server = new_arr(64);
  for (char **e = environ; e && *e; e++) {
    const char *eq = strchr(*e, '=');
    if (!eq) continue;
    PV k = {0};
    set_pstr(&k, new_str(*e, eq - *e));
    set_pstr(arr_lookup_w(env, &k), cstr(eq + 1));
    set_pstr(arr_lookup_w(server, &k), cstr(eq + 1));
  }
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  set_pstr(arr_set_cstr(server, "PHP_SELF"), cstr(script));
  set_pstr(arr_set_cstr(server, "SCRIPT_NAME"), cstr(script));
  set_pstr(arr_set_cstr(server, "SCRIPT_FILENAME"), cstr(script));
  set_pstr(arr_set_cstr(server, "PATH_TRANSLATED"), cstr(script));
  set_pstr(arr_set_cstr(server, "DOCUMENT_ROOT"), cstr(""));
  set_double(arr_set_cstr(server, "REQUEST_TIME_FLOAT"), (double)ts.tv_sec + ts.tv_nsec / 1e9);
  set_long(arr_set_cstr(server, "REQUEST_TIME"), (int64_t)ts.tv_sec);
  nfc_rc_retain(&av->rc);
  set_parr(arr_set_cstr(server, "argv"), av);
  set_long(arr_set_cstr(server, "argc"), argc);
  static const char *empty[] = {"_GET", "_POST", "_COOKIE", "_FILES", "_REQUEST", NULL};
  for (const char **n = empty; *n; n++) phprt_new_array(W(symtab_entry(g, *n)));
  set_parr(W(symtab_entry(g, "_ENV")), env);
  set_parr(W(symtab_entry(g, "_SERVER")), server);
  set_parr(W(symtab_entry(g, "argv")), av);
  set_long(W(symtab_entry(g, "argc")), argc);
}

/* The program: runs the entry file with the global variables. */
void phprt_run_main(const char *path) {
  PV p = {0}, r = {0};
  set_pstr(&p, cstr(path));
  memset(&r, 0, sizeof r);
  cur_symtab = globals_table();
  phprt_include(&r, &p, PHPRT_REQUIRE, NULL, NULL, NULL);
}

/* Runs the registered file PATH in the global scope, as the entry file runs, and gives the value it returns (its
 * top-level `return`, else 1): lib/poly's PHP backend runs each eval so. */
void phprt_run_file(PV *ret, const char *path) {
  PV p = {0};
  set_pstr(&p, cstr(path));
  cur_symtab = globals_table();
  phprt_include(ret, &p, PHPRT_REQUIRE, NULL, NULL, NULL);
}

/* lib/poly's PHP backend (lib/poly/nfcpoly_php.cpp) gives each nfcpoly::Context a world of its own in the one runtime
 * of the process: phprt_world_mark notes how many functions, classes, constants and global variables there are when the
 * context starts, and phprt_world_reset forgets those declared since (the script's and the host's), newest first, so
 * that the next context starts from the runtime's own declarations and may declare the same names. */
void phprt_world_mark(int64_t mark[4]) {
  init_builtins();
  if (!functions) functions = new_arr(16);
  PArr *t[4] = {functions, classes, constants, globals_table()};
  for (int i = 0; i < 4; i++) mark[i] = t[i] ? t[i]->n : 0;
}
void phprt_world_reset(const int64_t mark[4]) {
  PArr *t[4] = {functions, classes, constants, globals_table()};
  for (int i = 0; i < 4; i++)
    while (t[i] && t[i]->n > mark[i]) arr_remove(t[i], t[i]->n - 1);
  cur_symtab = globals_table();
}
/* The class NAME, or NULL when there is none (no error, no autoload). */
PClass *phprt_class_lookup(const char *name) { return find_class(name, (int64_t)strlen(name)); }

/* Runs a prelude file (runtime/spl.php) for its declarations, in a scope of its own. */
void phprt_run_prelude(PFn fn) {
  PArr *save_tab = cur_symtab;
  const char *save_file = phprt_file;
  int save_line = phprt_line, save_strict = phprt_strict;
  cur_symtab = new_arr(4);
  PV r = {0};
  memset(&r, 0, sizeof r);
  fn(&r, NULL, 0, NULL, NULL);
  cur_symtab = save_tab;
  phprt_file = save_file;
  phprt_line = save_line;
  phprt_strict = save_strict;
}

int phprt_static_fresh(PV *storage) { return storage->tag == PHP_UNDEF; }

static uint64_t get_u64(const unsigned char **p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; i++) v |= (uint64_t)(*p)[i] << (8 * i);
  *p += 8;
  return v;
}

static PV decode_const(const unsigned char **p) {
  PV v = {0};
  memset(&v, 0, sizeof v);
  switch (*(*p)++) {
    case 'N': set_null(&v); break;
    case 'T': set_bool(&v, 1); break;
    case 'F': set_bool(&v, 0); break;
    case 'i': set_long(&v, (int64_t)get_u64(p)); break;
    case 'd': {
      uint64_t bits = get_u64(p);
      double d;
      memcpy(&d, &bits, 8);
      set_double(&v, d);
      break;
    }
    case 's': {
      int64_t n = (int64_t)get_u64(p);
      set_pstr(&v, new_str((const char *)*p, n));
      *p += n;
      break;
    }
    case 'A': {
      int64_t n = (int64_t)get_u64(p);
      PArr *a = new_arr(n + 1);
      PV t = {0};
      set_parr(&t, a);
      for (int64_t i = 0; i < n; i++) {
        PV key = {0};
        int has_key = **p != 'n';
        if (has_key) key = decode_const(p);
        else (*p)++;
        PV val = decode_const(p);
        phprt_array_add(&t, has_key ? &key : NULL, &val);
      }
      v = t;
      break;
    }
  }
  return v;
}

const char *phprt_name(const PV *v) {
  const PV *d = deref(v);
  if (d->tag == PHP_ARRAY || d->tag == PHP_OBJECT) {
    if (d->tag == PHP_OBJECT && obj(d)->cls->tostring) return to_str(d)->s;
    fatalf("Error", "Method name must be a string");
  }
  return to_str(d)->s;
}

void phprt_array_const(PV *dst, PV *cache, const char *data, long len) {
  (void)len;
  if (cache->tag != PHP_ARRAY) {
    const unsigned char *p = (const unsigned char *)data;
    *cache = decode_const(&p);
  }
  phprt_copy(dst, cache);
}

/* ---------------------------------------------------------------- constants */

void phprt_define(const char *name, const PV *v) {
  if (!constants) constants = new_arr(16);
  if (arr_find_cstr(constants, name) >= 0) {
    warnf("Constant %s already defined", name);
    return;
  }
  *arr_set_cstr(constants, name) = pv_copy(v);
}

void phprt_constant(PV *dst, const char *name) {
  const char *n = name[0] == '\\' ? name + 1 : name;
  int64_t e = constants ? arr_find_cstr(constants, n) : -1;
  if (e < 0) fatalf("Error", "Undefined constant \"%s\"", n);
  phprt_copy(dst, &constants->vals[e]);
}

/* An unqualified constant in a namespace: NAME (qualified), else the global FALLBACK. */
void phprt_constant_ns(PV *dst, const char *name, const char *fallback) {
  int64_t e = constants ? arr_find_cstr(constants, name) : -1;
  if (e < 0) e = constants ? arr_find_cstr(constants, fallback) : -1;
  if (e < 0) fatalf("Error", "Undefined constant \"%s\"", name);
  phprt_copy(dst, &constants->vals[e]);
}

int constant_lookup(const char *name, PV *out) {
  int64_t e = constants ? arr_find_cstr(constants, name) : -1;
  if (e < 0) return 0;
  *out = pv_copy(&constants->vals[e]);
  return 1;
}

/* ---------------------------------------------------------------- classes */

static PClass *lookup_class(const char *name, int64_t len) {
  init_builtins();
  if (len > 0 && name[0] == '\\') {
    name++;
    len--;
  }
  PV k = {0};
  set_pstr(&k, lower_str(name, len));
  int64_t e = arr_find(classes, &k);
  free(str(&k));
  return e < 0 ? NULL : ptr_of(&classes->vals[e]);
}

PClass *find_class(const char *name, int64_t len) { return lookup_class(name, len); }

/* spl_autoload_register's callables, in order */
static PV *autoloaders;
static int nautoloaders;

void phprt_autoload_register(const PV *callable, int prepend) {
  autoloaders = realloc(autoloaders, sizeof(PV) * (size_t)(nautoloaders + 1));
  if (!autoloaders) exit(255);
  if (prepend) {
    memmove(autoloaders + 1, autoloaders, sizeof(PV) * (size_t)nautoloaders);
    autoloaders[0] = pv_copy(callable);
  } else {
    autoloaders[nautoloaders] = pv_copy(callable);
  }
  nautoloaders++;
}

void phprt_autoload_unregister(const PV *callable) {
  for (int i = 0; i < nautoloaders; i++)
    if (identical(&autoloaders[i], callable)) {
      memmove(autoloaders + i, autoloaders + i + 1, sizeof(PV) * (size_t)(nautoloaders - i - 1));
      nautoloaders--;
      return;
    }
}

void phprt_autoload_functions(PV *dst) {
  PArr *a = new_arr(nautoloaders + 1);
  for (int i = 0; i < nautoloaders; i++) *arr_append(a) = pv_copy(&autoloaders[i]);
  set_parr(W(dst), a);
}

/* The class NAME, loaded by the autoloaders when it is not declared yet. */
PClass *load_class(const char *name, int64_t len) {
  PClass *c = lookup_class(name, len);
  if (c || !nautoloaders) return c;
  if (len > 0 && name[0] == '\\') {
    name++;
    len--;
  }
  static const char *loading[64];
  static int nloading;
  for (int i = 0; i < nloading; i++)
    if ((int64_t)strlen(loading[i]) == len && strncasecmp(loading[i], name, (size_t)len) == 0) return NULL;
  PV arg = {0};
  set_pstr(&arg, new_str(name, len));
  if (nloading < 64) loading[nloading++] = str(&arg)->s;
  /* the loaders run other files: the code that named the class is still where it was */
  const char *file = phprt_file;
  int line = phprt_line, strict = phprt_strict;
  for (int i = 0; i < nautoloaders && !c; i++) {
    PCall call;
    PV r, a = arg;
    memset(&r, 0, sizeof r);
    phprt_resolve_callable(&call, &autoloaders[i]);
    phprt_call(&call, &r, &a, 1);
    c = lookup_class(name, len);
  }
  phprt_file = file;
  phprt_line = line;
  phprt_strict = strict;
  nloading--;
  return c;
}

/* An anonymous class: declared (its slot set) already? */
int phprt_class_ready(PClass **slot) { return *slot != NULL; }

/* A class named in the code: cached in the module's SLOT once found. */
PClass *phprt_class_cached(PClass **slot, const char *name) {
  if (*slot) return *slot;
  return *slot = phprt_class(name);
}

PClass *phprt_class(const char *name) {
  PClass *c = load_class(name, (int64_t)strlen(name));
  if (!c) fatalf("Error", "Class \"%s\" not found", name[0] == '\\' ? name + 1 : name);
  return c;
}

PClass *phprt_class_parent(PClass *cls) {
  if (!cls) phprt_fatal("Error", "Cannot use \"parent\" when no class scope is active");
  if (!cls->parent) phprt_fatal("Error", "Cannot use \"parent\" when current class scope has no parent");
  return cls->parent;
}

int instance_of_class(const PClass *c, const PClass *of) {
  if (!of) return 0;
  for (; c; c = c->parent) {
    if (c == of) return 1;
    for (int i = 0; i < c->nifaces; i++)
      if (instance_of_class(c->ifaces[i], of)) return 1;
  }
  return 0;
}

PClass *phprt_class_of(const PV *v0) {
  const PV *v = deref(v0);
  if (v->tag == PHP_OBJECT) return obj(v)->cls;
  if (v->tag == PHP_STRING) return phprt_class(str(v)->s);
  phprt_fatal("Error", "Cannot use a scalar value as a class name");
}

void phprt_class_name(PV *dst, PClass *cls) { set_pstr(W(dst), cls->name); }

void phprt_set_obj(PV *dst, PObj *o) {
  if (o) set_pobj(W(dst), o);
  else memset(dst, 0, sizeof *dst);
}

PClass *phprt_class_begin(const char *name, const char *parent, int flags) {
  init_builtins();
  if (lookup_class(name, (int64_t)strlen(name))) {
    fflush(stdout);
    fprintf(stderr, "PHP Fatal error:  Cannot declare class %s, because the name is already in use\n", name);
    exit(255);
  }
  PClass *c = xalloc(sizeof *c);
  memset(c, 0, sizeof *c);
  c->name = cstr(name);
  c->lname = lower_str(name, (int64_t)strlen(name));
  c->flags = flags;
  c->methods = new_arr(8);
  c->consts = new_arr(4);
  c->const_flags = new_arr(4);
  c->sprops = new_arr(4);
  c->sprop_flags = new_arr(4);
  c->cases = new_arr(4);
  if (parent) {
    c->parent = phprt_class(parent);
    if (c->parent->flags & PHPCLASS_FINAL) {
      fflush(stdout);
      fprintf(stderr, "PHP Fatal error:  Class %s cannot extend final class %s\n", name, c->parent->name->s);
      exit(255);
    }
    if (c->parent->flags & PHPCLASS_INTERFACE) {
      fflush(stdout);
      fprintf(stderr, "PHP Fatal error:  Class %s cannot extend interface %s\n", name, c->parent->name->s);
      exit(255);
    }
    c->native = c->parent->native;
  }
  PV k = {0};
  set_pstr(&k, c->lname);
  set_ptr(arr_lookup_w(classes, &k), c);
  return c;
}

/* class_alias: another (lowercased) name for the same class */
void phprt_class_alias(PClass *c, const char *alias) {
  size_t n = strlen(alias);
  char *l = xalloc(n + 1);
  for (size_t i = 0; i <= n; i++) l[i] = (char)tolower((unsigned char)alias[i]);
  PV k = {0};
  set_pstr(&k, new_str(l, (int64_t)n));
  free(l);
  set_ptr(arr_lookup_w(classes, &k), c);
}

PArr *phprt_all_classes(void) { return classes; }

void phprt_class_iface(PClass *c, const char *iface) {
  PClass *i = phprt_class(iface);
  c->ifaces = realloc(c->ifaces, sizeof(PClass *) * (size_t)(c->nifaces + 1));
  c->ifaces[c->nifaces++] = i;
}

static PMethod *find_method(const PClass *c, const char *lname) {
  int64_t e = arr_find_cstr(c->methods, lname);
  return e < 0 ? NULL : ptr_of(&c->methods->vals[e]);
}

/* Of each PHP function: its parameter text (phprt_closure_new's INFO without bound variables), for the closures made of
 * it, and its Reflection array (phprt_fn_reflect). A hash table by the function's address. */
typedef struct {
  PFn fn;
  const char *info, *refl;
} FnMeta;
static FnMeta *metas;
static size_t cap_metas, nmetas;

static FnMeta *fn_meta(PFn fn, int create) {
  if (!cap_metas) {
    if (!create) return NULL;
    cap_metas = 1024;
    metas = calloc(cap_metas, sizeof *metas);
    if (!metas) exit(255);
  }
  if (create && 2 * (nmetas + 1) > cap_metas) {
    FnMeta *old = metas;
    size_t oc = cap_metas;
    cap_metas *= 2;
    metas = calloc(cap_metas, sizeof *metas);
    if (!metas) exit(255);
    nmetas = 0;
    for (size_t i = 0; i < oc; i++)
      if (old[i].fn) *fn_meta(old[i].fn, 1) = old[i];
    free(old);
  }
  size_t h = (size_t)(((uintptr_t)fn >> 4) * 0x9E3779B97F4A7C15ull) & (cap_metas - 1);
  for (;; h = (h + 1) & (cap_metas - 1)) {
    if (metas[h].fn == fn) return &metas[h];
    if (!metas[h].fn) {
      if (!create) return NULL;
      metas[h].fn = fn;
      nmetas++;
      return &metas[h];
    }
  }
}

static void add_info(PFn fn, const char *info) {
  if (!fn || !info) return;
  fn_meta(fn, 1)->info = info;
}

const char *fn_info(PFn fn) {
  FnMeta *m = fn ? fn_meta(fn, 0) : NULL;
  return m ? m->info : NULL;
}

void phprt_fn_reflect(PFn fn, const char *refl) {
  if (fn) fn_meta(fn, 1)->refl = refl;
}

static const char *fn_refl(PFn fn) {
  FnMeta *m = fn ? fn_meta(fn, 0) : NULL;
  return m ? m->refl : NULL;
}

void phprt_class_method(PClass *c, const char *name, PFn fn, int flags, int64_t byref, const char *info) {
  add_info(fn, info);
  PMethod *m = xalloc(sizeof *m);
  m->name = cstr(name);
  m->fn = fn;
  m->flags = flags;
  m->byref = byref;
  m->decl = c;
  m->refl = NULL;
  PStr *ln = lower_str(name, (int64_t)strlen(name));
  set_ptr(arr_set_cstr(c->methods, ln->s), m);
}

void phprt_method_reflect(PClass *c, const char *name, const char *refl) {
  PStr *ln = lower_str(name, (int64_t)strlen(name));
  int64_t e = arr_find_cstr(c->methods, ln->s);
  if (e < 0) return;
  PMethod *m = ptr_of(&c->methods->vals[e]);
  m->refl = refl;
  /* and by its function, for ReflectionFunction of a closure made of the method ($o->m(...), Closure::fromCallable) */
  if (m->fn && !fn_refl(m->fn)) phprt_fn_reflect(m->fn, refl);
}

void phprt_class_reflect(PClass *c, const char *refl) { c->refl = refl; }

static PProp *new_prop(PClass *c, const char *name, int flags, const char *type) {
  PProp *p = xalloc(sizeof *p);
  memset(p, 0, sizeof *p);
  p->name = cstr(name);
  p->key = p->name;
  p->flags = flags;
  p->type = type;
  p->decl = c;
  if (!type) set_null(&p->dflt);
  return p;
}

/* The class's own declared properties until it is linked (then the full list, inherited first). */
typedef struct PropList {
  PProp **p;
  int n;
} PropList;

void phprt_class_prop(PClass *c, const char *name, int flags, const char *type) {
  PProp *p = new_prop(c, name, flags, type);
  if (flags & PHPM_STATIC) {
    PV *slot = arr_set_cstr(c->sprops, name);
    memset(slot, 0, sizeof *slot);
    PRef *r = make_ref_at(slot);
    if (type) memset(&r->val, 0, sizeof r->val);
    set_ptr(arr_set_cstr(c->sprop_flags, name), p);
    return;
  }
  c->props = realloc(c->props, sizeof(PProp) * (size_t)(c->nprops + 1));
  c->props[c->nprops++] = *p;
}

void phprt_class_prop_default(PClass *c, const char *name, const PV *v) {
  int64_t e = arr_find_cstr(c->sprop_flags, name);
  if (e >= 0) {
    int64_t s = arr_find_cstr(c->sprops, name);
    ref_of(&c->sprops->vals[s])->val = pv_copy(v);
    return;
  }
  /* the linked list of a class holds pointers to the declaring class's PProp (see link_props) */
  PProp **pp = (PProp **)c->props;
  for (int i = 0; i < c->nprops; i++)
    if (pp[i]->decl == c && strcmp(pp[i]->name->s, name) == 0) {
      pp[i]->dflt = pv_copy(v);
      pp[i]->has_default = 1;
      return;
    }
}

void phprt_class_init(PClass *c, PFn init) { c->init = init; }

/* A class's constants are evaluated by its init function in the order written; one that names a constant written
 * later (php evaluates them when first used) reads null while the init runs and asks for another pass (const_retry),
 * which sees the later ones set. */
static int init_depth, const_retry;

void phprt_class_ensure(PClass *c) {
  for (; c; c = c->parent) {
    if (c->init_state) continue;
    c->init_state = 1;
    for (int i = 0; i < c->nifaces; i++) phprt_class_ensure(c->ifaces[i]);
    if (c->init) {
      const char *file = phprt_file;
      int line = phprt_line, strict = phprt_strict;
      int outer_retry = const_retry;
      init_depth++;
      for (int pass = 0; pass < 8; pass++) {
        const_retry = 0;
        PV r = {0};
        memset(&r, 0, sizeof r);
        c->init(&r, NULL, 0, NULL, c);
        if (!const_retry) break;
      }
      init_depth--;
      const_retry = outer_retry;
      phprt_file = file;
      phprt_line = line;
      phprt_strict = strict;
    }
  }
}

void phprt_class_const(PClass *c, const char *name, int flags) {
  PV *slot = arr_set_cstr(c->consts, name);
  memset(slot, 0, sizeof *slot);
  PRef *r = make_ref_at(slot);
  memset(&r->val, 0, sizeof r->val);
  set_long(arr_set_cstr(c->const_flags, name), flags);
}

void phprt_class_const_set(PClass *c, const char *name, const PV *v) {
  int64_t e = arr_find_cstr(c->consts, name);
  ref_of(&c->consts->vals[e])->val = pv_copy(v);
}

void phprt_class_case(PClass *c, const char *name) {
  PObj *o = xalloc(sizeof *o);
  o->cls = c;
  o->id = 0;
  o->native = NULL;
  o->props = new_arr(2);
  set_pstr(arr_set_cstr(o->props, "name"), cstr(name));
  set_pobj(arr_set_cstr(c->cases, name), o);
}

void phprt_class_case_set(PClass *c, const char *name, const PV *v) {
  int64_t e = arr_find_cstr(c->cases, name);
  *arr_set_cstr(obj(&c->cases->vals[e])->props, "value") = pv_copy(v);
}

static void die_compile(const char *fmt, ...) {
  va_list ap;
  fflush(stdout);
  fputs("PHP Fatal error:  ", stderr);
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
  exit(255);
}

static PTraitUse *uses_of(PClass *c) {
  if (!c->uses) {
    c->uses = xalloc(sizeof *c->uses);
    memset(c->uses, 0, sizeof *c->uses);
  }
  return c->uses;
}

void phprt_class_use(PClass *c, const char *trait) {
  PClass *t = phprt_class(trait);
  if (!(t->flags & PHPCLASS_TRAIT))
    die_compile("%s cannot use %s - it is not a trait", c->name->s, t->name->s);
  PTraitUse *u = uses_of(c);
  u->traits = realloc(u->traits, sizeof(PClass *) * (size_t)(u->ntraits + 1));
  u->traits[u->ntraits++] = t;
}

static struct PTraitAdapt *new_adapt(PClass *c, const char *trait, const char *method) {
  PTraitUse *u = uses_of(c);
  u->ad = realloc(u->ad, sizeof *u->ad * (size_t)(u->nad + 1));
  struct PTraitAdapt *a = &u->ad[u->nad++];
  memset(a, 0, sizeof *a);
  a->trait = trait ? phprt_class(trait) : NULL;
  a->method = lower_str(method, (int64_t)strlen(method))->s;
  return a;
}

void phprt_class_trait_exclude(PClass *c, const char *trait, const char *method) {
  /* `T::m insteadof U`: U's m is left out */
  new_adapt(c, trait, method)->exclude = 1;
}

void phprt_class_trait_alias(PClass *c, const char *trait, const char *method, const char *alias, int flags) {
  struct PTraitAdapt *a = new_adapt(c, trait, method);
  a->alias = alias ? (char *)cstr(alias)->s : NULL;
  a->flags = flags;
}

static void add_trait_method(PClass *c, PArr *own, const char *name, PMethod *m, int flags) {
  PStr *ln = lower_str(name, (int64_t)strlen(name));
  if (arr_find_cstr(own, ln->s) >= 0) return; /* the class's own (or an earlier trait's) wins */
  PMethod *cp = xalloc(sizeof *cp);
  *cp = *m;
  cp->name = cstr(name);
  cp->decl = c;
  if (flags) cp->flags = (cp->flags & ~(PHPM_PUBLIC | PHPM_PROTECTED | PHPM_PRIVATE)) | flags;
  set_ptr(arr_set_cstr(own, ln->s), cp);
}

/* The members of C's traits copied into C (its own methods win over a trait's). */
static void merge_traits(PClass *c) {
  PTraitUse *u = c->uses;
  if (!u) return;
  /* aliases first: `m as protected` changes the method's own entry */
  for (int i = 0; i < u->nad; i++) {
    struct PTraitAdapt *a = &u->ad[i];
    if (a->exclude) continue;
    for (int j = 0; j < u->ntraits; j++) {
      PClass *t = u->traits[j];
      if (a->trait && a->trait != t) continue;
      PMethod *m = find_method(t, a->method);
      if (!m) continue;
      if (a->alias) add_trait_method(c, c->methods, a->alias, m, a->flags);
      else add_trait_method(c, c->methods, m->name->s, m, a->flags);
      break;
    }
  }
  for (int j = 0; j < u->ntraits; j++) {
    PClass *t = u->traits[j];
    for (int64_t e = 0; e < t->methods->n; e++) {
      PMethod *m = ptr_of(&t->methods->vals[e]);
      const char *ln = str(&t->methods->keys[e])->s;
      int excluded = 0;
      for (int i = 0; i < u->nad; i++) {
        struct PTraitAdapt *a = &u->ad[i];
        /* `T::m insteadof U`: U loses m (phprt_class_trait_exclude(c, U, m)) */
        if (a->exclude && strcmp(a->method, ln) == 0 && a->trait == t) excluded = 1;
      }
      if (!excluded) add_trait_method(c, c->methods, m->name->s, m, 0);
    }
    PProp **pl = (PProp **)t->props;
    for (int i = 0; i < t->nprops; i++) {
      int have = 0;
      for (int k = 0; k < c->nprops; k++) have |= strcmp(c->props[k].name->s, pl[i]->name->s) == 0;
      if (have) continue;
      c->props = realloc(c->props, sizeof(PProp) * (size_t)(c->nprops + 1));
      PProp *p = &c->props[c->nprops++];
      *p = *pl[i];
      p->decl = c;
      p->key = p->name;
    }
    for (int64_t e = 0; e < t->sprops->n; e++) {
      if (arr_find(c->sprops, &t->sprops->keys[e]) >= 0) continue;
      PV *slot = arr_lookup_w(c->sprops, &t->sprops->keys[e]);
      memset(slot, 0, sizeof *slot);
      PRef *r = make_ref_at(slot);
      r->val = pv_copy(&ref_of(&t->sprops->vals[e])->val);
      PProp *tp = ptr_of(&t->sprop_flags->vals[arr_find(t->sprop_flags, &t->sprops->keys[e])]);
      PProp *cp = xalloc(sizeof *cp);
      *cp = *tp;
      cp->decl = c;
      set_ptr(arr_lookup_w(c->sprop_flags, &t->sprops->keys[e]), cp);
    }
    for (int64_t e = 0; e < t->consts->n; e++)
      if (arr_find(c->consts, &t->consts->keys[e]) < 0) {
        *arr_lookup_w(c->consts, &t->consts->keys[e]) = t->consts->vals[e];
        *arr_lookup_w(c->const_flags, &t->consts->keys[e]) = t->const_flags->vals[arr_find(t->const_flags, &t->consts->keys[e])];
      }
  }
  c->uses = NULL;
}

PClass *phprt_method_scope(PClass *called, PObj *self, const char *lname, PFn fn) {
  PClass *k = self ? self->cls : called;
  for (PClass *x = k; x; x = x->parent) {
    PMethod *m = find_method(x, lname);
    if (m && m->fn == fn) return m->decl;
  }
  for (PClass *x = k; x; x = x->parent)
    for (int64_t e = 0; e < x->methods->n; e++) {
      PMethod *m = ptr_of(&x->methods->vals[e]);
      if (m->fn == fn) return m->decl;
    }
  return called ? called : k;
}

void phprt_class_end(PClass *c) {
  merge_traits(c);
  PClass *p = c->parent;
  /* properties: the parent's (shared PProp), redeclared ones replaced in place, then the new ones */
  PProp **list = NULL;
  int n = 0;
  if (p) {
    PProp **pl = (PProp **)p->props;
    list = xalloc(sizeof(PProp *) * (size_t)(p->nprops + c->nprops + 1));
    for (int i = 0; i < p->nprops; i++) list[n++] = pl[i];
  } else {
    list = xalloc(sizeof(PProp *) * (size_t)(c->nprops + 1));
  }
  for (int i = 0; i < c->nprops; i++) {
    PProp *own = xalloc(sizeof *own);
    *own = c->props[i];
    int j;
    for (j = 0; j < n; j++)
      if (!(list[j]->flags & PHPM_PRIVATE) && strcmp(list[j]->name->s, own->name->s) == 0) break;
    if (j == n)
      for (int k = 0; k < n; k++)
        if (strcmp(list[k]->name->s, own->name->s) == 0) {
          /* an ancestor's private property of the same name stays: this one is stored apart */
          Buf b = {0};
          buf_puts(&b, "\1");
          buf_puts(&b, c->name->s);
          buf_puts(&b, "\1");
          buf_puts(&b, own->name->s);
          own->key = buf_str(&b);
          break;
        }
    if (j < n) {
      if ((list[j]->flags & PHPM_PUBLIC) && !(own->flags & PHPM_PUBLIC))
        die_compile("Access level to %s::$%s must be public (as in class %s)", c->name->s, own->name->s,
                    list[j]->decl->name->s);
      list[j] = own;
    } else {
      list[n++] = own;
    }
  }
  free(c->props);
  c->props = (PProp *)list;
  c->nprops = n;
  /* interfaces: the parent's and the interfaces' own parents are found through instance_of_class */
  /* methods: the parent's, then the interfaces' (abstract), then the class's own */
  PArr *own = c->methods;
  c->methods = new_arr(own->n + 8);
  if (p)
    for (int64_t e = 0; e < p->methods->n; e++) *arr_lookup_w(c->methods, &p->methods->keys[e]) = p->methods->vals[e];
  for (int i = 0; i < c->nifaces; i++) {
    PClass *f = c->ifaces[i];
    for (int64_t e = 0; e < f->methods->n; e++)
      if (arr_find(c->methods, &f->methods->keys[e]) < 0)
        *arr_lookup_w(c->methods, &f->methods->keys[e]) = f->methods->vals[e];
    for (int64_t e = 0; e < f->consts->n; e++)
      if (arr_find(c->consts, &f->consts->keys[e]) < 0) {
        PV *slot = arr_lookup_w(c->consts, &f->consts->keys[e]);
        *slot = f->consts->vals[e];
        *arr_lookup_w(c->const_flags, &f->consts->keys[e]) = f->const_flags->vals[arr_find(f->const_flags, &f->consts->keys[e])];
      }
  }
  for (int64_t e = 0; e < own->n; e++) {
    int64_t pe = arr_find(c->methods, &own->keys[e]);
    if (pe >= 0) {
      PMethod *pm = ptr_of(&c->methods->vals[pe]), *m = ptr_of(&own->vals[e]);
      if ((pm->flags & PHPM_FINAL) && !(pm->flags & PHPM_PRIVATE))
        die_compile("Cannot override final method %s::%s()", pm->decl->name->s, pm->name->s);
      if ((pm->flags & PHPM_PUBLIC) && !(m->flags & PHPM_PUBLIC) && !(pm->flags & PHPM_PRIVATE) &&
          strcmp(str(&own->keys[e])->s, "__construct") != 0)
        die_compile("Access level to %s::%s() must be public (as in class %s)", c->name->s, m->name->s,
                    pm->decl->name->s);
    }
    *arr_lookup_w(c->methods, &own->keys[e]) = own->vals[e];
  }
  /* constants and static properties: the parent's boxes are shared unless redeclared */
  if (p) {
    for (int64_t e = 0; e < p->consts->n; e++)
      if (arr_find(c->consts, &p->consts->keys[e]) < 0) {
        PV *slot = arr_lookup_w(c->consts, &p->consts->keys[e]);
        *slot = p->consts->vals[e];
        *arr_lookup_w(c->const_flags, &p->consts->keys[e]) = p->const_flags->vals[arr_find(p->const_flags, &p->consts->keys[e])];
      }
    for (int64_t e = 0; e < p->sprops->n; e++)
      if (arr_find(c->sprops, &p->sprops->keys[e]) < 0) {
        PProp *pp = ptr_of(&p->sprop_flags->vals[arr_find(p->sprop_flags, &p->sprops->keys[e])]);
        if (pp->flags & PHPM_PRIVATE) continue;
        *arr_lookup_w(c->sprops, &p->sprops->keys[e]) = p->sprops->vals[e];
        set_ptr(arr_lookup_w(c->sprop_flags, &p->sprops->keys[e]), pp);
      }
  }
  c->ctor = find_method(c, "__construct");
  c->tostring = find_method(c, "__tostring");
  c->dtor = find_method(c, "__destruct");
  c->invoke = find_method(c, "__invoke");
  c->get = find_method(c, "__get");
  c->set = find_method(c, "__set");
  c->isset = find_method(c, "__isset");
  c->unset = find_method(c, "__unset");
  c->call = find_method(c, "__call");
  c->callstatic = find_method(c, "__callstatic");
  if (c->tostring && !instance_of_class(c, lookup_class("Stringable", 10))) {
    PClass *s = lookup_class("Stringable", 10);
    c->ifaces = realloc(c->ifaces, sizeof(PClass *) * (size_t)(c->nifaces + 1));
    c->ifaces[c->nifaces++] = s;
  }
  /* an instantiable class implements every abstract method */
  if (!(c->flags & (PHPCLASS_ABSTRACT | PHPCLASS_INTERFACE | PHPCLASS_TRAIT))) {
    int nab = 0;
    const char *first_c = NULL, *first_m = NULL;
    for (int64_t e = 0; e < c->methods->n; e++) {
      PMethod *m = ptr_of(&c->methods->vals[e]);
      if (m->flags & PHPM_ABSTRACT || (m->decl->flags & PHPCLASS_INTERFACE)) {
        if (!nab++) {
          first_c = m->decl->name->s;
          first_m = m->name->s;
        }
      }
    }
    if (nab)
      die_compile("Class %s contains %d abstract method%s and must therefore be declared abstract or implement the "
                  "remaining methods (%s::%s%s)",
                  c->name->s, nab, nab == 1 ? "" : "s", first_c, first_m, nab > 1 ? ", ..." : "");
  }
  c->linked = 1;
}

/* ---------------------------------------------------------------- objects */

/* The property of class C stored under KEY. */
static int prop_index(const PClass *c, const char *key) {
  PProp **pl = (PProp **)c->props;
  for (int i = 0; i < c->nprops; i++)
    if (strcmp(pl[i]->key->s, key) == 0) return i;
  return -1;
}

/* The property NAME of class C as code in SCOPE sees it: SCOPE's own private one first, else the one that is not an
 * ancestor's private property (the last declared). */
static int prop_visible(const PClass *c, const char *name, const PClass *scope) {
  PProp **pl = (PProp **)c->props;
  int found = -1;
  for (int i = 0; i < c->nprops; i++) {
    if (strcmp(pl[i]->name->s, name) != 0) continue;
    if ((pl[i]->flags & PHPM_PRIVATE) && pl[i]->decl == scope) return i;
    if (found < 0 || !(pl[i]->flags & PHPM_PRIVATE) || pl[i]->decl == c) found = i;
  }
  return found;
}

const PProp *obj_prop_info(PObj *o, const PStr *key) {
  int i = prop_index(o->cls, key->s);
  return i < 0 ? NULL : ((PProp **)o->cls->props)[i];
}

/* The objects with a __destruct, in creation order: objects are never freed, so their destructors run when the
 * program ends (php's shutdown pass over the objects still alive). */
static PObj **dtor_objs;
static int64_t ndtor_objs, capdtor_objs;

PObj *new_obj(PClass *cls) {
  PObj *o = xalloc(sizeof *o);
  memset(o, 0, sizeof *o);  /* every flag starts clear (destructed, ...) */
  o->cls = cls;
  o->id = ++next_obj_id;
  o->native = NULL;
  if (!cls->init_state) phprt_class_ensure(cls);
  o->props = new_arr(cls->nprops + 2);
  PProp **pl = (PProp **)cls->props;
  for (int i = 0; i < cls->nprops; i++) {
    PV *slot = arr_set_cstr(o->props, pl[i]->key->s);
    if (pl[i]->has_default) *slot = pv_copy(&pl[i]->dflt);
    else if (pl[i]->type) memset(slot, 0, sizeof *slot);
    else set_null(slot);
  }
  if (cls->native == 2) {
    set_pstr(arr_set_cstr(o->props, "file"), cstr(phprt_file));
    set_long(arr_set_cstr(o->props, "line"), phprt_line);
  }
  if (cls->dtor) {
    if (ndtor_objs == capdtor_objs) {
      capdtor_objs = capdtor_objs ? capdtor_objs * 2 : 64;
      dtor_objs = realloc(dtor_objs, sizeof(PObj *) * (size_t)capdtor_objs);
    }
    dtor_objs[ndtor_objs++] = o;
  }
  return o;
}

static int can_access(int flags, const PClass *decl, const PClass *scope) {
  if (flags & PHPM_PRIVATE) return scope == decl;
  if (flags & PHPM_PROTECTED) return scope && (instance_of_class(scope, decl) || instance_of_class(decl, scope));
  return 1;
}

static const char *scope_text(const PClass *scope, char *buf, size_t n) {
  if (!scope) return "global scope";
  snprintf(buf, n, "scope %s", scope->name->s);
  return buf;
}

static const char *vis_word(int flags) { return flags & PHPM_PRIVATE ? "private" : "protected"; }

PArr *obj_props_array(PObj *o, PClass *scope, int mangle) {
  PArr *a = new_arr(o->props->n + 1);
  if (o->cls == phprt_closure_class) {
    /* php's debug info of a Closure: function (a first-class callable), static (the bound variables), this,
     * parameter */
    PClosure *k = o->native;
    const char *info = k->info ? k->info : "|";
    const char *bar = strchr(info, '|');
    if (k->is_static == 2) set_pstr(arr_set_cstr(a, "function"), cstr(k->name));
    if (bar && bar > info) {
      PArr *st = new_arr(4);
      const char *p = info;
      int64_t i = 0;
      while (p < bar) {
        const char *e = p;
        while (e < bar && *e != ' ') e++;
        PV key = {0};
        set_pstr(&key, new_str(p, e - p));
        if (i < k->uses->n) {
          const PV *u = &k->uses->vals[i];
          /* a variable bound by reference stays one (var_dump marks it) */
          *arr_lookup_w(st, &key) = u->tag == PHP_REFERENCE ? *u : pv_copy(u);
        }
        i++;
        p = e < bar ? e + 1 : e;
      }
      set_parr(arr_set_cstr(a, "static"), st);
    }
    if (k->self) {
      set_pobj(arr_set_cstr(a, "this"), k->self);
    }
    if (bar && bar[1]) {
      PArr *pa = new_arr(4);
      const char *p = bar + 1;
      while (*p) {
        const char *e = p;
        while (*e && *e != ' ') e++;
        int opt = e > p && e[-1] == '?';
        const char *q = strncmp(p, "...", 3) == 0 ? p + 3 : p;
        PV key = {0};
        set_pstr(&key, new_str(q, (e - q) - opt));
        set_pstr(arr_lookup_w(pa, &key), cstr(opt ? "<optional>" : "<required>"));
        p = *e ? e + 1 : e;
      }
      set_parr(arr_set_cstr(a, "parameter"), pa);
    }
    return a;
  }
  for (int64_t e = 0; e < o->props->n; e++) {
    const PV *k = &o->props->keys[e];
    if (o->props->vals[e].tag == PHP_UNDEF) continue;
    const PProp *pi = obj_prop_info(o, str(k));
    PV key = *k;
    if (pi) {
      set_pstr(&key, pi->name);
      k = &key;
    }
    if (pi && (pi->flags & (PHPM_PRIVATE | PHPM_PROTECTED))) {
      if (mangle) {
        const char *cn = pi->flags & PHPM_PRIVATE ? pi->decl->name->s : "*";
        Buf b = {0};
        buf_put(&b, "", 1);
        buf_puts(&b, cn);
        buf_put(&b, "", 1);
        buf_put(&b, str(k)->s, str(k)->len);
        set_pstr(&key, buf_str(&b));
      } else if (!can_access(pi->flags, pi->decl, scope)) {
        continue;
      }
    }
    PV *slot = arr_lookup_w(a, &key);
    *slot = pv_copy(&o->props->vals[e]);
  }
  return a;
}

int compare_objects(PObj *a, PObj *b) {
  if (a == b) return 0;
  if (a->cls != b->cls || (a->cls->flags & PHPCLASS_ENUM)) return 1;
  for (int64_t e = 0; e < a->props->n; e++) {
    int64_t f = arr_find(b->props, &a->props->keys[e]);
    if (f < 0) return 1;
    int c = compare(&a->props->vals[e], &b->props->vals[f]);
    if (c) return c;
  }
  return a->props->n == b->props->n ? 0 : 1;
}

static void call_method(PMethod *m, PObj *self, PClass *called, PV *ret, PV *args, int nargs) {
  PV r = {0};
  memset(&r, 0, sizeof r);
  m->fn(&r, args, nargs, (m->flags & PHPM_STATIC) ? NULL : self, called);
  *ret = r;
}

/* $obj[...] on an ArrayAccess object: METHOD called with the N values of ARGS; 0 when O is no ArrayAccess. */
int array_access(PObj *o, const char *method, PV *ret, const PV *args, int n) {
  static PClass *aa;
  if (!aa) aa = lookup_class("ArrayAccess", 11);
  if (!instance_of_class(o->cls, aa)) return 0;
  PCall c;
  PV a[2], r;
  memset(&r, 0, sizeof r);
  for (int i = 0; i < n; i++) a[i] = pv_copy(deref(&args[i]));
  phprt_resolve_method(&c, (PV[]){{.tag = PHP_OBJECT, .v = (int64_t)(intptr_t)o}}, method, NULL);
  phprt_call(&c, &r, a, n);
  if (ret) *ret = r;
  return 1;
}

PStr *obj_to_str(PObj *o) {
  if (!o->cls->tostring) fatalf("Error", "Object of class %s could not be converted to string", o->cls->name->s);
  PV r = {0};
  call_method(o->cls->tostring, o, o->cls, &r, NULL, 0);
  if (deref(&r)->tag != PHP_STRING)
    fatalf("TypeError", "%s::__toString(): Return value must be of type string, %s returned", o->cls->name->s,
           type_name(&r));
  return str(deref(&r));
}

/* The object in the place or value V, or an Error naming WHAT (read, assign, ...) for another value. */
static PObj *object_for(const PV *v, const char *name, const char *what) {
  const PV *x = deref(v);
  if (x->tag == PHP_OBJECT) return obj(x);
  fatalf("Error", "Attempt to %s property \"%s\" on %s", what, name, type_name(x));
}

/* The property NAME of O: its entry in O->props (-1: none) after the visibility check from SCOPE (ERR 0: report
 * nothing, return -2 when it is not visible). */
static int64_t prop_entry(PObj *o, const char *name, PClass *scope, int err) {
  int i = prop_visible(o->cls, name, scope);
  if (i >= 0) {
    PProp *pi = ((PProp **)o->cls->props)[i];
    if (!can_access(pi->flags, pi->decl, scope)) {
      if (!err) return -2;
      fatalf("Error", "Cannot access %s property %s::$%s", vis_word(pi->flags), o->cls->name->s, name);
    }
    return arr_find_cstr(o->props, pi->key->s);
  }
  return arr_find_cstr(o->props, name);
}

/* The guards of __get, __set, __isset and __unset, as Zend's: while one runs for an object's property, the same access
 * to that property of that object inside it is a plain one (__set's $this->$name = $value creates the property). A
 * throw out of the magic method drops the guards pushed since the try it lands in. */
enum { MG_GET = 1, MG_SET = 2, MG_ISSET = 4, MG_UNSET = 8 };
typedef struct {
  PObj *o;
  PStr *name;
  int kind;
} MagicGuard;
static MagicGuard *mguards;
static int nmguards, capmguards;

static int magic_guarded(PObj *o, const char *name, int kind) {
  for (int i = nmguards - 1; i >= 0; i--)
    if (mguards[i].o == o && mguards[i].kind == kind && !strcmp(mguards[i].name->s, name)) return 1;
  return 0;
}

static void magic_call1(PMethod *m, PObj *o, PV *ret, const char *name, const PV *extra) {
  PV args[2];
  set_pstr(&args[0], cstr(name));
  if (extra) args[1] = pv_copy(extra);
  int kind = m == o->cls->get ? MG_GET : m == o->cls->set ? MG_SET : m == o->cls->isset ? MG_ISSET : MG_UNSET;
  if (nmguards == capmguards) {
    capmguards = capmguards ? capmguards * 2 : 16;
    mguards = realloc(mguards, sizeof(MagicGuard) * (size_t)capmguards);
  }
  mguards[nmguards++] = (MagicGuard){o, str(&args[0]), kind};
  call_method(m, o, o->cls, ret, args, extra ? 2 : 1);
  nmguards--;
}

void phprt_prop_r(PV *dst, const PV *ov, const char *name, PClass *scope, int quiet) {
  const PV *x = deref(ov);
  if (x->tag != PHP_OBJECT) {
    if (!quiet) warnf("Attempt to read property \"%s\" on %s", name, type_name(x));
    set_null(W(dst));
    return;
  }
  PObj *o = obj(x);
  int64_t e = prop_entry(o, name, scope, (!o->cls->get || magic_guarded(o, name, MG_GET)) && !quiet);
  if (e >= 0 && o->props->vals[e].tag != PHP_UNDEF) {
    phprt_assign(dst, &o->props->vals[e]);
    return;
  }
  /* ?? and the like ask __isset first when there is one (zend_std_read_property's BP_VAR_IS), then __get */
  int use_get = o->cls->get && !magic_guarded(o, name, MG_GET);
  if (quiet && o->cls->isset && !magic_guarded(o, name, MG_ISSET)) {
    PV r = {0};
    magic_call1(o->cls->isset, o, &r, name, NULL);
    if (!phprt_truthy(&r)) {
      set_null(W(dst));
      return;
    }
    if (use_get) {
      magic_call1(o->cls->get, o, &r, name, NULL);
      *W(dst) = r;
      return;
    }
  } else if (use_get) {
    PV r = {0};
    magic_call1(o->cls->get, o, &r, name, NULL);
    *W(dst) = r;
    return;
  }
  if (e == -2) {
    set_null(W(dst));
    return;
  }
  if (e >= 0) {
    if (quiet) {
      set_null(W(dst));
      return;
    }
    fatalf("Error", "Typed property %s::$%s must not be accessed before initialization",
           obj_prop_info(o, str(&o->props->keys[e]))->decl->name->s, name);
  }
  if (!quiet) warnf("Undefined property: %s::$%s", o->cls->name->s, name);
  set_null(W(dst));
}

static int check_prop_type(PV *v, const PProp *pi, PObj *o);

static PV *prop_place(PObj *o, const char *name, PClass *scope, int for_write) {
  int64_t e = prop_entry(o, name, scope, 1);
  if (e < 0) {
    if (o->cls->flags & PHPCLASS_ENUM) fatalf("Error", "Cannot create dynamic property %s::$%s", o->cls->name->s, name);
    int dynamic = 0;
    for (PClass *k = o->cls; k && !dynamic; k = k->parent) dynamic = (k->flags & PHPCLASS_DYNAMIC) != 0;
    if (!dynamic && strcmp(o->cls->name->s, "stdClass") != 0 && o->cls->native != 1)
      deprecatedf("Creation of dynamic property %s::$%s is deprecated", o->cls->name->s, name);
    PV *slot = arr_set_cstr(o->props, name);
    set_null(slot);
    return slot;
  }
  const PProp *pi = obj_prop_info(o, str(&o->props->keys[e]));
  if (pi && (pi->flags & PHPM_READONLY)) {
    if (o->props->vals[e].tag != PHP_UNDEF || !for_write)
      fatalf("Error", "Cannot modify readonly property %s::$%s", o->cls->name->s, name);
    if (scope != pi->decl) {
      char buf[300];
      fatalf("Error", "Cannot initialize readonly property %s::$%s from %s", o->cls->name->s, name,
             scope_text(scope, buf, sizeof buf));
    }
  }
  return &o->props->vals[e];
}

PV *phprt_prop_w(PV *ov, const char *name, PClass *scope) {
  PV *x = W(ov);
  if (x->tag != PHP_OBJECT) object_for(x, name, "modify");
  PObj *o = obj(x);
  PV *p = prop_place(o, name, scope, 0);
  if (p->tag == PHP_UNDEF) {
    int i = prop_visible(o->cls, name, scope);
    const PProp *pi = i < 0 ? NULL : ((PProp **)o->cls->props)[i];
    if (pi && pi->type)
      fatalf("Error", "Typed property %s::$%s must not be accessed before initialization", pi->decl->name->s, name);
  }
  return p;
}

void phprt_prop_assign(PV *dst, PV *ov, const char *name, const PV *v, PClass *scope) {
  PV *x = W(ov);
  if (x->tag != PHP_OBJECT) object_for(x, name, "assign");
  PObj *o = obj(x);
  PV val = pv_copy(v);
  if (o->cls->set && !magic_guarded(o, name, MG_SET)) {
    int64_t e = prop_entry(o, name, scope, 0);
    if (e < 0) {
      PV r = {0};
      magic_call1(o->cls->set, o, &r, name, &val);
      if (dst) *dst = val;
      return;
    }
  }
  PV *p = prop_place(o, name, scope, 1);
  int i = prop_visible(o->cls, name, scope);
  if (i >= 0) {
    PProp *pi = ((PProp **)o->cls->props)[i];
    if (pi->type && !check_prop_type(&val, pi, o)) {
      PV t = val;
      fatalf("TypeError", "Cannot assign %s to property %s::$%s of type %s", type_name(&t), pi->decl->name->s, name,
             pi->type);
    }
  }
  *W(p) = val;
  if (dst) *dst = pv_copy(&val);
}

int phprt_isset_prop(const PV *ov, const char *name, PClass *scope) {
  const PV *x = deref(ov);
  if (x->tag != PHP_OBJECT) return 0;
  PObj *o = obj(x);
  int64_t e = prop_entry(o, name, scope, 0);
  if (e >= 0) return phprt_isset(&o->props->vals[e]);
  if (o->cls->isset && !magic_guarded(o, name, MG_ISSET)) {
    PV r = {0};
    magic_call1(o->cls->isset, o, &r, name, NULL);
    return phprt_truthy(&r);
  }
  return 0;
}

void phprt_unset_prop(PV *ov, const char *name, PClass *scope) {
  PV *x = W(ov);
  if (x->tag != PHP_OBJECT) return;
  PObj *o = obj(x);
  int magic = o->cls->unset && !magic_guarded(o, name, MG_UNSET);
  int64_t e = prop_entry(o, name, scope, !magic); /* an inaccessible one goes to __unset */
  if (e < 0) {
    if (magic) {
      PV r = {0};
      magic_call1(o->cls->unset, o, &r, name, NULL);
    }
    return;
  }
  const PProp *pi = obj_prop_info(o, str(&o->props->keys[e]));
  if (pi && (pi->flags & PHPM_READONLY)) fatalf("Error", "Cannot unset readonly property %s::$%s", o->cls->name->s, name);
  if (pi) {
    phprt_release(&o->props->vals[e]);
  } else {
    phprt_release(&o->props->vals[e]);
    arr_remove(o->props, e);
  }
}

static PV *sprop_at(PClass *cls, const char *name, PClass *scope, int check) {
  if (!cls->init_state) phprt_class_ensure(cls);
  int64_t e = arr_find_cstr(cls->sprops, name);
  if (e < 0) fatalf("Error", "Access to undeclared static property %s::$%s", cls->name->s, name);
  PProp *pi = ptr_of(&cls->sprop_flags->vals[arr_find_cstr(cls->sprop_flags, name)]);
  if (!can_access(pi->flags, pi->decl, scope))
    fatalf("Error", "Cannot access %s property %s::$%s", vis_word(pi->flags), cls->name->s, name);
  PV *p = &cls->sprops->vals[e];
  if (check && pi->type && ref_of(p)->val.tag == PHP_UNDEF)
    fatalf("Error", "Typed static property %s::$%s must not be accessed before initialization", pi->decl->name->s, name);
  return p;
}

PV *phprt_sprop(PClass *cls, const char *name, PClass *scope) { return sprop_at(cls, name, scope, 1); }

void phprt_sprop_q(PV *dst, PClass *cls, const char *name, PClass *scope) {
  if (!cls->init_state) phprt_class_ensure(cls);
  int64_t e = arr_find_cstr(cls->sprops, name), f = arr_find_cstr(cls->sprop_flags, name);
  if (e < 0 || f < 0) {
    set_null(W(dst));
    return;
  }
  PProp *pi = ptr_of(&cls->sprop_flags->vals[f]);
  if (!can_access(pi->flags, pi->decl, scope) || ref_of(&cls->sprops->vals[e])->val.tag == PHP_UNDEF) {
    set_null(W(dst));
    return;
  }
  phprt_copy(dst, &cls->sprops->vals[e]);
}
PV *phprt_sprop_w(PClass *cls, const char *name, PClass *scope) { return sprop_at(cls, name, scope, 0); }

void phprt_cconst(PV *dst, PClass *cls, const char *name, PClass *scope) {
  int64_t e = arr_find_cstr(cls->cases, name);
  if (e >= 0) {
    phprt_copy(dst, &cls->cases->vals[e]);
    return;
  }
  e = arr_find_cstr(cls->consts, name);
  if (e < 0) fatalf("Error", "Undefined constant %s::%s", cls->name->s, name);
  int flags = (int)cls->const_flags->vals[arr_find_cstr(cls->const_flags, name)].v;
  if (!can_access(flags ? flags : PHPM_PUBLIC, cls, scope) && !(flags & PHPM_PROTECTED && scope))
    fatalf("Error", "Cannot access %s constant %s::%s", vis_word(flags), cls->name->s, name);
  const PV *v = &cls->consts->vals[e];
  if (ref_of(v)->val.tag == PHP_UNDEF) phprt_class_ensure(cls);
  if (ref_of(v)->val.tag == PHP_UNDEF && init_depth) {
    const_retry = 1;
    set_null(W(dst));
    return;
  }
  if (ref_of(v)->val.tag == PHP_UNDEF) fatalf("Error", "Cannot use %s::%s before it is evaluated", cls->name->s, name);
  phprt_copy(dst, v);
}

int phprt_instanceof(const PV *v, PClass *cls) {
  const PV *x = deref(v);
  return x->tag == PHP_OBJECT && instance_of_class(obj(x)->cls, cls);
}

int phprt_instanceof_dyn(const PV *v, const PV *cls) {
  const PV *c = deref(cls);
  if (c->tag == PHP_OBJECT) return phprt_instanceof(v, obj(c)->cls);
  if (c->tag != PHP_STRING) phprt_fatal("Error", "Class name must be a valid object or a string");
  return phprt_instanceof_name(v, str(c)->s);
}

int phprt_instanceof_name(const PV *v, const char *name) {
  const PV *x = deref(v);
  if (x->tag != PHP_OBJECT) return 0;
  PClass *c = lookup_class(name, (int64_t)strlen(name));
  return c && instance_of_class(obj(x)->cls, c);
}

void phprt_clone(PV *dst, const PV *v, PClass *scope) {
  const PV *x = deref(v);
  if (x->tag != PHP_OBJECT) phprt_fatal("Error", "__clone method called on non-object");
  PObj *o = obj(x);
  if (o->cls->flags & PHPCLASS_ENUM) fatalf("Error", "Trying to clone an uncloneable object of class %s", o->cls->name->s);
  PObj *c = xalloc(sizeof *c);
  *c = *o;
  c->id = ++next_obj_id;
  c->props = arr_copy(o->props);
  if (o->native && o->cls == phprt_closure_class) {
    PClosure *k = xalloc(sizeof *k);
    *k = *(PClosure *)o->native;
    c->native = k;
  }
  set_pobj(W(dst), c);
  PMethod *m = find_method(o->cls, "__clone");
  if (m) {
    if (!can_access(m->flags, m->decl, scope)) {
      char buf[300];
      fatalf("Error", "Call to %s %s::__clone() from %s", vis_word(m->flags), o->cls->name->s,
             scope_text(scope, buf, sizeof buf));
    }
    PV r = {0};
    call_method(m, c, c->cls, &r, NULL, 0);
  }
}

/* ---------------------------------------------------------------- types */

/* Whether V matches the type TYPE (one name, lowercased compare) in mode STRICT; a weak scalar conversion is made in
 * place when CONVERT. */
static int match_one(PV *v, const char *t, size_t n, int strict, int convert, PClass *self_cls) {
  char name[128];
  if (n >= sizeof name) n = sizeof name - 1;
  memcpy(name, t, n);
  name[n] = 0;
  char lname[128];
  for (size_t i = 0; i <= n; i++) lname[i] = (char)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]);
  unsigned tag = v->tag == PHP_UNDEF ? PHP_NULL : v->tag;
  int simple = 0;
  if (!strcmp(lname, "mixed")) return 1;
  if (!strcmp(lname, "null") || !strcmp(lname, "void")) return tag == PHP_NULL;
  if (!strcmp(lname, "false")) return tag == PHP_FALSE;
  if (!strcmp(lname, "true")) return tag == PHP_TRUE;
  if (!strcmp(lname, "bool")) simple = PHPTYPE_BOOL;
  else if (!strcmp(lname, "int")) simple = PHPTYPE_INT;
  else if (!strcmp(lname, "float")) simple = PHPTYPE_FLOAT;
  else if (!strcmp(lname, "string")) simple = PHPTYPE_STRING;
  else if (!strcmp(lname, "array")) return tag == PHP_ARRAY;
  else if (!strcmp(lname, "object")) return tag == PHP_OBJECT;
  else if (!strcmp(lname, "iterable"))
    return tag == PHP_ARRAY || (tag == PHP_OBJECT && instance_of_class(obj(v)->cls, lookup_class("Traversable", 11)));
  else if (!strcmp(lname, "callable")) {
    PCall c;
    extern int resolve_callable_quiet(PCall *c, const PV *callable, PClass *scope);
    return resolve_callable_quiet(&c, v, phprt_scope);
  } else if (!strcmp(lname, "self") || !strcmp(lname, "static")) {
    return tag == PHP_OBJECT && self_cls && instance_of_class(obj(v)->cls, self_cls);
  } else {
    if (tag != PHP_OBJECT) return 0;
    PClass *c = lookup_class(name, (int64_t)n);
    return c && instance_of_class(obj(v)->cls, c);
  }
  /* scalars */
  if ((simple == PHPTYPE_BOOL && (tag == PHP_TRUE || tag == PHP_FALSE)) || (simple == PHPTYPE_INT && tag == PHP_LONG) ||
      (simple == PHPTYPE_FLOAT && tag == PHP_DOUBLE) || (simple == PHPTYPE_STRING && tag == PHP_STRING))
    return 1;
  if (simple == PHPTYPE_FLOAT && tag == PHP_LONG) {
    if (convert) set_double(v, (double)v->v);
    return 1;
  }
  if (strict || !convert) return 0;
  if (tag == PHP_NULL || tag == PHP_ARRAY || tag == PHP_OBJECT) {
    if (tag == PHP_OBJECT && simple == PHPTYPE_STRING && obj(v)->cls->tostring) {
      set_pstr(v, obj_to_str(obj(v)));
      return 1;
    }
    return 0;
  }
  return coerce_core(v, simple, 0);
}

/* V against the type text TYPES (`?T`, `A|B`, `A&B`): 1 when it matches (converted in place in weak mode). */
static int match_type(PV *v, const char *types, int strict, PClass *self_cls) {
  if (v->tag == PHP_UNDEF) set_null(v);
  const char *t = types;
  if (*t == '?') {
    if (v->tag == PHP_NULL) return 1;
    t++;
  }
  if (strchr(t, '&')) {
    for (const char *p = t;;) {
      const char *q = strchr(p, '&');
      size_t n = q ? (size_t)(q - p) : strlen(p);
      if (!match_one(v, p, n, 1, 0, self_cls)) return 0;
      if (!q) return 1;
      p = q + 1;
    }
  }
  /* exact matches first, then the weak conversions in PHP's order */
  for (int pass = 0; pass < 2; pass++) {
    for (const char *p = t;;) {
      const char *q = strchr(p, '|');
      size_t n = q ? (size_t)(q - p) : strlen(p);
      if (match_one(v, p, n, strict, pass == 1, self_cls)) return 1;
      if (!q) break;
      p = q + 1;
    }
    if (strict) {
      /* int to float is the one conversion strict mode makes */
      if (v->tag == PHP_LONG && (strstr(t, "float"))) {
        set_double(v, (double)v->v);
        return 1;
      }
      return 0;
    }
  }
  return 0;
}

static int check_prop_type(PV *v, const PProp *pi, PObj *o) {
  (void)o;
  return match_type(v, pi->type, phprt_strict, pi->decl);
}

void phprt_coerce_t(PV *v, const char *types, int strict, const char *fname, int argno, const char *pname) {
  PV *x = W(v);
  if (match_type(x, types, strict, phprt_scope)) return;
  const char *given = x->tag == PHP_TRUE || x->tag == PHP_FALSE ? "bool" : type_name(x);
  if (argno == 0) fatalf("TypeError", "%s(): Return value must be of type %s, %s returned", fname, types, given);
  fatalf("TypeError", "%s(): Argument #%d ($%s) must be of type %s, %s given%s", fname, argno, pname, types, given,
         called_in());
}

/* ---------------------------------------------------------------- calls */

/* NAME(): the function NAME, else FALLBACK (an unqualified call in a namespace falls back to the global function). */
void phprt_resolve_fn(PCall *c, const char *name, const char *fallback) {
  PV v = {0};
  set_pstr(&v, cstr(name));
  if (fallback && resolve_callable_quiet(c, &v, NULL)) return;
  if (fallback) set_pstr(&v, cstr(fallback));
  if (!resolve_callable_x(c, &v, NULL, 0)) fatalf("Error", "Call to undefined function %s()", name);
}

void phprt_reg_fn(const char *name, PFn fn, int64_t byref, const char *info) {
  add_info(fn, info);
  if (!functions) functions = new_arr(16);
  {
    PStr *ln = lower_str(name, (int64_t)strlen(name));
    if (arr_find_cstr(functions, ln->s) >= 0 || builtin_lookup(ln->s) >= 0)
      fatalf("Error", "Cannot redeclare %s()", name);
  }
  PCall *c = xalloc(sizeof *c);
  memset(c, 0, sizeof *c);
  c->fn = fn;
  c->byref = byref;
  c->builtin = -1;
  c->name = name;
  PStr *ln = lower_str(name, (int64_t)strlen(name));
  set_ptr(arr_set_cstr(functions, ln->s), c);
}

enum { CALL_NOOP = 1, CALL_MAGIC = 2, CALL_MAGIC_STATIC = 4 };

static void set_method_call(PCall *c, PMethod *m, PObj *self, PClass *called) {
  memset(c, 0, sizeof *c);
  c->fn = m->fn;
  c->byref = m->byref;
  c->builtin = -1;
  c->name = m->name->s;
  c->self = (m->flags & PHPM_STATIC) ? NULL : self;
  c->called = called;
}

/* Method NAME of class CLS for an object O (NULL: a static call) from SCOPE: 1 found (C set), 0 not found; an
 * inaccessible one raises the Error when ERR, else returns 0. */
static int resolve_in_class(PCall *c, PClass *cls, const char *name, PObj *o, PClass *called, PClass *scope, int err) {
  PStr *ln = lower_str(name, (int64_t)strlen(name));
  PMethod *m = find_method(cls, ln->s);
  /* a private method of the scope class is found before the object's own (zend_get_parent_private_method) */
  if (scope && scope != cls && instance_of_class(cls, scope)) {
    PMethod *sm = find_method(scope, ln->s);
    if (sm && (sm->flags & PHPM_PRIVATE) && sm->decl == scope) m = sm;
  }
  if (!m) return 0;
  if (!can_access(m->flags, m->decl, scope)) {
    if (!err) return 0;
    if ((o && cls->call) || (!o && cls->callstatic)) return 0;
    char buf[300];
    fatalf("Error", "Call to %s method %s::%s() from %s", vis_word(m->flags), cls->name->s, m->name->s,
           scope_text(scope, buf, sizeof buf));
  }
  if ((m->flags & PHPM_ABSTRACT) && !o) {
    if (!err) return 0;
    fatalf("Error", "Cannot call abstract method %s::%s()", m->decl->name->s, m->name->s);
  }
  set_method_call(c, m, o, called);
  return 1;
}

void phprt_resolve_method(PCall *c, const PV *ov, const char *name, PClass *scope) {
  const PV *x = deref(ov);
  if (x->tag != PHP_OBJECT) fatalf("Error", "Call to a member function %s() on %s", name, type_name(x));
  PObj *o = obj(x);
  if (o->cls == phprt_closure_class) {
    PStr *ln = lower_str(name, (int64_t)strlen(name));
    if (!strcmp(ln->s, "__invoke")) {
      phprt_resolve_callable(c, x);
      return;
    }
  }
  if (resolve_in_class(c, o->cls, name, o, o->cls, scope, 1)) return;
  if (o->cls->call) {
    set_method_call(c, o->cls->call, o, o->cls);
    c->flags = CALL_MAGIC;
    c->name = name;
    c->byref = 0;
    return;
  }
  fatalf("Error", "Call to undefined method %s::%s()", o->cls->name->s, name);
}

void phprt_resolve_static(PCall *c, PClass *cls, const char *name, PObj *self, PClass *called, PClass *scope, int kind) {
  PObj *o = self && instance_of_class(self->cls, cls) ? self : NULL;
  PClass *fwd = kind != 0 && called ? called : cls;
  if (o && kind == 0) fwd = o->cls;
  PStr *ln = lower_str(name, (int64_t)strlen(name));
  PMethod *m = find_method(cls, ln->s);
  if (m && !(m->flags & PHPM_STATIC) && !o) {
    if (cls->callstatic) m = NULL;
    else fatalf("Error", "Non-static method %s::%s() cannot be called statically", m->decl->name->s, m->name->s);
  }
  if (m && resolve_in_class(c, cls, name, o, fwd, scope, 1)) return;
  if (o && cls->call) {
    set_method_call(c, cls->call, o, fwd);
    c->flags = CALL_MAGIC;
    c->name = name;
    c->byref = 0;
    return;
  }
  if (cls->callstatic) {
    set_method_call(c, cls->callstatic, NULL, fwd);
    c->flags = CALL_MAGIC;
    c->name = name;
    c->byref = 0;
    return;
  }
  fatalf("Error", "Call to undefined method %s::%s()", cls->name->s, name);
}

void phprt_resolve_new(PCall *c, PV *dst, PClass *cls, PClass *scope) {
  if (cls->flags & PHPCLASS_INTERFACE) fatalf("Error", "Cannot instantiate interface %s", cls->name->s);
  if (cls->flags & PHPCLASS_TRAIT) fatalf("Error", "Cannot instantiate trait %s", cls->name->s);
  if (cls->flags & PHPCLASS_ENUM) fatalf("Error", "Cannot instantiate enum %s", cls->name->s);
  if (cls->flags & PHPCLASS_ABSTRACT) fatalf("Error", "Cannot instantiate abstract class %s", cls->name->s);
  if (cls == phprt_closure_class) phprt_fatal("Error", "Instantiation of class Closure is not allowed");
  PObj *o = new_obj(cls);
  set_pobj(dst, o);
  memset(c, 0, sizeof *c);
  c->builtin = -1;
  if (!cls->ctor) {
    c->flags = CALL_NOOP;
    return;
  }
  PMethod *m = cls->ctor;
  if (!can_access(m->flags, m->decl, scope)) {
    char buf[300];
    fatalf("Error", "Call to %s %s::__construct() from %s", vis_word(m->flags), cls->name->s,
           scope_text(scope, buf, sizeof buf));
  }
  set_method_call(c, m, o, cls);
}

int phprt_call_byref(const PCall *c, int i) { return i < 64 && ((c->byref >> i) & 1); }

void phprt_call(PCall *c, PV *ret, PV *args, int nargs) {
  PV r = {0};
  memset(&r, 0, sizeof r);
  if (c->flags & CALL_NOOP) {
    set_null(ret);
    return;
  }
  if (c->flags & CALL_MAGIC) {
    PV margs[2];
    set_pstr(&margs[0], cstr(c->name));
    PArr *a = new_arr(nargs + 1);
    for (int i = 0; i < nargs; i++) *arr_append(a) = pv_copy(&args[i]);
    set_parr(&margs[1], a);
    c->fn(&r, margs, 2, c->self, c->called);
  } else if (c->fn) {
    c->fn(&r, args, nargs, c->self, c->called);
  } else {
    builtin_call(c->builtin, &r, args, nargs);
  }
  *ret = r;
}

void call_fn(PCall *c, PV *ret, PV *args, int nargs) { phprt_call(c, ret, args, nargs); }

void phprt_func_num_args(PV *dst, int nargs) { set_long(W(dst), nargs); }

void phprt_func_get_args(PV *dst, PV *args, int nargs, const PV *i) {
  if (i) {
    int64_t k = get_long(deref(i));
    if (k < 0 || k >= nargs) {
      if (k < 0) fatalf("ValueError", "func_get_arg(): Argument #1 ($position) must be greater than or equal to 0");
      fatalf("ValueError", "func_get_arg(): Argument #1 ($position) must be less than the number of the arguments passed to the currently executed function");
    }
    phprt_copy(dst, deref(&args[k]));
    return;
  }
  PArr *a = new_arr(nargs + 1);
  for (int k = 0; k < nargs; k++) *arr_append(a) = pv_copy(deref(&args[k]));
  set_parr(W(dst), a);
}

/* ---------------------------------------------------------------- named arguments */

static const char *builtin_params(int id) {
  static const struct {
    const char *name, *params;
  } table[] = {
#define PARAMS(n, p) {n, p},
#include "../php_builtin_params.inc"
#undef PARAMS
  };
  const char *name = builtin_name(id);
  for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
    if (strcmp(table[i].name, name) == 0) return table[i].params;
  return NULL;
}

typedef struct Param {
  const char *name; /* after $ */
  int len, optional, variadic;
  const char *dflt; /* a builtin's =DEFAULT, or NULL */
} Param;

/* The parameters of the function C calls (its info text: "$a &$b? ...$c?"); -1 if unknown. */
static int call_params(const PCall *c, Param *out, int max) {
  const char *info = NULL;
  if (c->fn && c->self && c->self->cls == phprt_closure_class && ((PClosure *)c->self->native)->fn == c->fn) {
    info = ((PClosure *)c->self->native)->info;
    if (info && strchr(info, '|')) info = strchr(info, '|') + 1;
  } else if (c->fn) {
    info = fn_info(c->fn);
    if (info && strchr(info, '|')) info = strchr(info, '|') + 1;
  } else if (c->builtin >= 0) {
    info = builtin_params(c->builtin);
  }
  if (!info) return -1;
  int n = 0;
  const char *p = info;
  while (*p && n < max) {
    while (*p == ' ') p++;
    if (!*p) break;
    Param *q = &out[n++];
    memset(q, 0, sizeof *q);
    if (*p == '&') p++;
    if (!strncmp(p, "...", 3)) {
      q->variadic = 1;
      p += 3;
    }
    if (*p == '$') p++;
    q->name = p;
    while (*p && *p != ' ' && *p != '?') p++;
    q->len = (int)(p - q->name);
    if (*p == '?') {
      q->optional = 1;
      p++;
      if (*p == '=') q->dflt = ++p;
    }
    while (*p && *p != ' ') p++;
  }
  return n;
}

/* A builtin's default (php_builtin_params.inc's =DEFAULT); 0 if there is none to give. */
static int builtin_default(const char *d, PV *v) {
  memset(v, 0, sizeof *v);
  switch (*d) {
    case 'N': set_null(v); return 1;
    case 'T': set_bool(v, 1); return 1;
    case 'F': set_bool(v, 0); return 1;
    case 'i': set_long(v, strtoll(d + 1, NULL, 10)); return 1;
    case 'd': set_double(v, strtod(d + 1, NULL)); return 1;
    case 'a': set_parr(v, new_arr(1)); return 1;
    case 's': {
      Buf b = {0};
      for (const char *h = d + 1; isxdigit((unsigned char)h[0]) && isxdigit((unsigned char)h[1]); h += 2) {
        char c = (char)strtol((char[]){h[0], h[1], 0}, NULL, 16);
        buf_put(&b, &c, 1);
      }
      set_pstr(v, buf_str(&b));
      return 1;
    }
    default: return 0;
  }
}

/* The named arguments a variadic parameter collects (phprt_variadic of the function called next takes them). */
static PArr *named_extra;

int phprt_arg_given(const PV *args, int nargs, int i) { return i < nargs && args[i].tag != PHP_UNDEF; }

void phprt_call_spread(PCall *c, PV *ret, const PV *list) {
  PArr *a = arr(deref(list));
  int64_t total = a->n;
  int nnamed = 0;
  for (int64_t e = 0; e < a->n; e++)
    if (a->vals[e].tag != PHP_UNDEF && a->keys[e].tag == PHP_STRING) nnamed++;
  PV *args = xalloc(sizeof(PV) * (size_t)(total + 64));
  int n = 0;
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    if (a->keys[e].tag == PHP_STRING) continue;
    /* a reference the call put there for a by-reference parameter stays one */
    if (a->vals[e].tag == PHP_REFERENCE && phprt_call_byref(c, n)) phprt_copy_ref(&args[n++], &a->vals[e]);
    else args[n++] = pv_copy(deref(&a->vals[e]));
  }
  if (!nnamed) {
    phprt_call(c, ret, args, n);
    free(args);
    return;
  }
  if (c->flags & CALL_MAGIC) {
    /* __call and __callStatic get the named arguments under their names */
    PV margs[2];
    set_pstr(&margs[0], cstr(c->name));
    PArr *m = new_arr(a->n + 1);
    for (int i = 0; i < n; i++) *arr_append(m) = args[i];
    for (int64_t e = 0; e < a->n; e++)
      if (a->vals[e].tag != PHP_UNDEF && a->keys[e].tag == PHP_STRING)
        *arr_lookup_w(m, &a->keys[e]) = pv_copy(deref(&a->vals[e]));
    set_parr(&margs[1], m);
    PV r = {0};
    memset(&r, 0, sizeof r);
    c->fn(&r, margs, 2, c->self, c->called);
    *ret = r;
    free(args);
    return;
  }
  Param ps[64];
  int np = call_params(c, ps, 64);
  if (np < 0) fatalf("Error", "Unknown named parameter $%s", str(&a->keys[0])->s);
  int variadic = np > 0 && ps[np - 1].variadic;
  int top = n;
  PArr *extra = NULL;
  for (int i = n; i < 64 + total; i++) memset(&args[i], 0, sizeof args[i]);
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF || a->keys[e].tag != PHP_STRING) continue;
    const char *k = str(&a->keys[e])->s;
    int idx = -1;
    for (int i = 0; i < np; i++)
      if (!ps[i].variadic && (int)strlen(k) == ps[i].len && !strncmp(ps[i].name, k, (size_t)ps[i].len)) idx = i;
    if (idx < 0) {
      if (!variadic) fatalf("Error", "Unknown named parameter $%s", k);
      if (!extra) extra = new_arr(4);
      *arr_lookup_w(extra, &a->keys[e]) = pv_copy(deref(&a->vals[e]));
      continue;
    }
    if (idx < n || args[idx].tag != PHP_UNDEF) fatalf("Error", "Named parameter $%s overwrites previous argument", k);
    args[idx] = pv_copy(deref(&a->vals[e]));
    if (idx + 1 > top) top = idx + 1;
  }
  /* the skipped parameters: a required one is an error; a builtin gets its default, a PHP function evaluates its own */
  for (int i = n; i < top; i++) {
    if (args[i].tag != PHP_UNDEF) continue;
    if (!ps[i].optional)
      fatalf("ArgumentCountError", "%s(): Argument #%d ($%.*s) not passed", c->name ? c->name : "{closure}", i + 1,
             ps[i].len, ps[i].name);
    if (!c->fn && !(ps[i].dflt && builtin_default(ps[i].dflt, &args[i])))
      fatalf("ArgumentCountError", "%s(): Argument #%d ($%.*s) must be passed explicitly, because the default value is not known",
             c->name, i + 1, ps[i].len, ps[i].name);
  }
  /* a required parameter after the last given one */
  for (int i = top; i < np; i++)
    if (!ps[i].optional && !ps[i].variadic)
      fatalf("ArgumentCountError", "%s(): Argument #%d ($%.*s) not passed", c->name ? c->name : "{closure}", i + 1,
             ps[i].len, ps[i].name);
  named_extra = extra;
  phprt_call(c, ret, args, top);
  named_extra = NULL;
  free(args);
}

int resolve_callable_quiet(PCall *c, const PV *v0, PClass *scope);

static int resolve_callable_x(PCall *c, const PV *v0, PClass *scope, int err) {
  const PV *v = deref(v0);
  memset(c, 0, sizeof *c);
  c->builtin = -1;
  if (v->tag == PHP_OBJECT) {
    PObj *o = obj(v);
    if (o->cls == phprt_closure_class) {
      PClosure *k = o->native;
      c->fn = k->fn;
      c->builtin = k->builtin;
      c->byref = k->byref;
      c->name = k->name;
      c->self = k->fn == NULL ? NULL : (k->is_static == 2 ? k->self : o);
      c->called = k->called;
      return 1;
    }
    if (o->cls->invoke) {
      set_method_call(c, o->cls->invoke, o, o->cls);
      return 1;
    }
    if (err) phprt_fatal("Error", "Object of type is not callable");
    return 0;
  }
  if (v->tag == PHP_STRING) {
    const char *s = str(v)->s;
    const char *dc = strstr(s, "::");
    if (dc) {
      PClass *cls = load_class(s, dc - s);
      if (!cls) {
        if (err) fatalf("Error", "Class \"%.*s\" not found", (int)(dc - s), s);
        return 0;
      }
      if (!err) {
        PStr *ln = lower_str(dc + 2, (int64_t)strlen(dc + 2));
        PMethod *m = find_method(cls, ln->s);
        if (!m || !(m->flags & PHPM_STATIC) || !can_access(m->flags, m->decl, scope)) return 0;
      }
      phprt_resolve_static(c, cls, dc + 2, NULL, NULL, scope, 0);
      return 1;
    }
    PStr *ln = lower_str(s[0] == '\\' ? s + 1 : s, (int64_t)strlen(s[0] == '\\' ? s + 1 : s));
    int64_t e = functions ? arr_find_cstr(functions, ln->s) : -1;
    if (e >= 0) {
      *c = *(PCall *)ptr_of(&functions->vals[e]);
      return 1;
    }
    int b = builtin_lookup(ln->s);
    if (b >= 0) {
      c->builtin = b;
      c->name = builtin_name(b);
      c->byref = builtin_byref(b);
      return 1;
    }
    if (err) fatalf("Error", "Call to undefined function %s()", s[0] == '\\' ? s + 1 : s);
    return 0;
  }
  if (v->tag == PHP_ARRAY) {
    PArr *a = arr(v);
    if (a->n != 2) {
      if (err) phprt_fatal("Error", "Array callback must have exactly two elements");
      return 0;
    }
    PV k0 = {0}, k1 = {0};
    set_long(&k0, 0);
    set_long(&k1, 1);
    int64_t e0 = arr_find(a, &k0), e1 = arr_find(a, &k1);
    if (e0 < 0 || e1 < 0 || deref(&a->vals[e1])->tag != PHP_STRING) {
      if (err) phprt_fatal("Error", "Array callback must have exactly two elements");
      return 0;
    }
    const PV *target = deref(&a->vals[e0]);
    const char *mname = str(deref(&a->vals[e1]))->s;
    if (target->tag == PHP_OBJECT) {
      PObj *o = obj(target);
      if (!err) return resolve_in_class(c, o->cls, mname, o, o->cls, scope, 0) || o->cls->call;
      phprt_resolve_method(c, target, mname, scope);
      return 1;
    }
    if (target->tag == PHP_STRING) {
      PClass *cls = load_class(str(target)->s, str(target)->len);
      if (!cls) {
        if (err) fatalf("Error", "Class \"%s\" not found", str(target)->s);
        return 0;
      }
      if (!err) {
        PStr *ln = lower_str(mname, (int64_t)strlen(mname));
        PMethod *m = find_method(cls, ln->s);
        return m && (m->flags & PHPM_STATIC) && can_access(m->flags, m->decl, scope);
      }
      phprt_resolve_static(c, cls, mname, NULL, NULL, scope, 0);
      return 1;
    }
    if (err) phprt_fatal("Error", "First array member is not a valid class name or object");
    return 0;
  }
  if (err) phprt_fatal("Error", "Value not callable");
  return 0;
}

void phprt_resolve_callable(PCall *c, const PV *v) { resolve_callable_x(c, v, phprt_scope, 1); }
int resolve_callable_quiet(PCall *c, const PV *v, PClass *scope) { return resolve_callable_x(c, v, scope, 0); }

void phprt_variadic(PV *dst, PV *args, int nargs, int first) {
  PArr *a = new_arr(nargs > first ? nargs - first : 1);
  PArr *extra = named_extra;
  named_extra = NULL;
  for (int i = first; i < nargs; i++) {
    PV *slot = arr_append(a);
    if (args[i].tag == PHP_REFERENCE) {
      nfc_rc_retain(&ref_of(&args[i])->rc);
      *slot = args[i];
    } else {
      *slot = pv_copy(&args[i]);
    }
  }
  if (extra)
    for (int64_t e = 0; e < extra->n; e++) *arr_lookup_w(a, &extra->keys[e]) = extra->vals[e];
  set_parr(W(dst), a);
}

/* ---------------------------------------------------------------- closures */

static PObj *closure_obj(PClosure **out) {
  init_builtins();
  PObj *o = new_obj((PClass *)phprt_closure_class);
  PClosure *k = xalloc(sizeof *k);
  memset(k, 0, sizeof *k);
  k->builtin = -1;
  k->name = "{closure}";
  o->native = k;
  *out = k;
  return o;
}

void phprt_closure_new(PV *dst, PFn fn, int64_t byref, int nuses, int is_static, PObj *self, PClass *scope, PClass *called,
                       const char *info) {
  PClosure *k;
  PObj *o = closure_obj(&k);
  k->info = info;
  k->fn = fn;
  k->byref = byref;
  k->uses = new_arr(nuses ? nuses : 1);
  k->self = is_static ? NULL : self;
  k->scope = scope;
  k->called = called ? called : scope;
  k->is_static = is_static;
  set_pobj(dst, o);
}

void phprt_closure_bind(PV *clo, int i, PV *val, int byref) {
  PClosure *k = obj(clo)->native;
  PV key = {0};
  set_long(&key, i);
  PV *slot = arr_lookup_w(k->uses, &key);
  if (byref) phprt_make_ref(slot, val);
  else *slot = pv_copy(val);
}

void phprt_closure_use(PObj *self, int i, PV *slot) {
  PClosure *k = self->native;
  PV *u = &k->uses->vals[i];
  if (u->tag == PHP_REFERENCE) phprt_assign_ref(slot, u);
  else phprt_assign(slot, u);
}

PObj *phprt_closure_this(PObj *self) { return ((PClosure *)self->native)->self; }
PClass *phprt_closure_scope(PObj *self) { return ((PClosure *)self->native)->scope; }
PClass *phprt_closure_called(PObj *self) { return ((PClosure *)self->native)->called; }

void phprt_closure_from_call(PV *dst, PCall *c) {
  PClosure *k;
  PObj *o = closure_obj(&k);
  k->fn = c->fn;
  k->builtin = c->builtin;
  k->byref = c->byref;
  k->name = c->name;
  k->self = c->self;
  k->called = c->called;
  k->scope = c->called;
  k->is_static = 2; /* calls FN with SELF as $this (a method), not with the closure */
  if (c->fn) k->info = fn_info(c->fn);
  k->uses = new_arr(1);
  set_pobj(dst, o);
}

/* Closure::call($newThis, ...$args) and bindTo($newThis): the closure with another $this. */
static void closure_bound(PV *dst, PObj *clo, PObj *nthis, PClass *scope) {
  PClosure *k = clo->native, *nk;
  PObj *o = closure_obj(&nk);
  *nk = *k;
  if (k->is_static == 2) {
    nk->self = nthis;
  } else {
    nk->self = nthis;
    nk->scope = scope;
    nk->called = nthis ? nthis->cls : scope;
  }
  set_pobj(dst, o);
}

static void m_closure_call(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)called;
  if (nargs < 1) phprt_fatal("ArgumentCountError", "Closure::call() expects at least 1 argument, 0 given");
  const PV *t = deref(&args[0]);
  if (t->tag != PHP_OBJECT) fatalf("TypeError", "Closure::call(): Argument #1 ($newThis) must be of type object, %s given", type_name(t));
  PV b = {0};
  closure_bound(&b, self, obj(t), obj(t)->cls);
  PCall c;
  phprt_resolve_callable(&c, &b);
  phprt_call(&c, ret, args + 1, nargs - 1);
}

static void m_closure_bindto(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)called;
  const PV *t = nargs > 0 ? deref(&args[0]) : &phprt_null_value;
  PClass *scope = ((PClosure *)self->native)->scope;
  if (nargs > 1) {
    const PV *s = deref(&args[1]);
    if (s->tag == PHP_OBJECT) scope = obj(s)->cls;
    else if (s->tag == PHP_NULL) scope = NULL;
    else if (strcmp(to_str(s)->s, "static") != 0) scope = phprt_class(to_str(s)->s);
  } else if (t->tag == PHP_OBJECT && !scope) {
    scope = NULL;
  }
  closure_bound(ret, self, t->tag == PHP_OBJECT ? obj(t) : NULL, scope);
}

static void m_closure_bind(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)self;
  if (nargs < 1 || deref(&args[0])->tag != PHP_OBJECT || obj(deref(&args[0]))->cls != phprt_closure_class)
    phprt_fatal("TypeError", "Closure::bind(): Argument #1 ($closure) must be of type Closure");
  m_closure_bindto(ret, args + 1, nargs - 1, obj(deref(&args[0])), called);
}

static void m_closure_fromcallable(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)self;
  (void)called;
  if (nargs < 1) phprt_fatal("ArgumentCountError", "Closure::fromCallable() expects exactly 1 argument, 0 given");
  const PV *v = deref(&args[0]);
  if (v->tag == PHP_OBJECT && obj(v)->cls == phprt_closure_class) {
    phprt_copy(ret, v);
    return;
  }
  PCall c;
  phprt_resolve_callable(&c, v);
  phprt_closure_from_call(ret, &c);
}

static void m_closure_invoke(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)called;
  PV v = {0};
  set_pobj(&v, self);
  PCall c;
  phprt_resolve_callable(&c, &v);
  phprt_call(&c, ret, args, nargs);
}

/* ---------------------------------------------------------------- exceptions */

static jmp_buf *handlers;
static int nhandlers, caphandlers;
static PV cur_exc;

static int *handler_silence; /* phprt_silence when each handler was pushed (an exception out of @expr ends it) */
static int *handler_guards;  /* nmguards then */

void *phprt_try_push(void) {
  if (nhandlers == caphandlers) {
    caphandlers = caphandlers ? caphandlers * 2 : 16;
    handlers = realloc(handlers, sizeof(jmp_buf) * (size_t)caphandlers);
    handler_silence = realloc(handler_silence, sizeof(int) * (size_t)caphandlers);
    handler_guards = realloc(handler_guards, sizeof(int) * (size_t)caphandlers);
  }
  handler_silence[nhandlers] = phprt_silence;
  handler_guards[nhandlers] = nmguards;
  return &handlers[nhandlers++];
}

void phprt_try_pop(void) {
  if (nhandlers > 0) nhandlers--;
}

static PV exc_prop(PObj *o, const char *name) {
  int64_t e = arr_find_cstr(o->props, name);
  return e < 0 ? phprt_null_value : *deref(&o->props->vals[e]);
}

/* Exception::__toString: the chain of previous exceptions, innermost first. */
static PStr *exception_string(PObj *o) {
  PStr *acc = NULL;
  for (PObj *e = o; e;) {
    PV msg = exc_prop(e, "message"), file = exc_prop(e, "file"), line = exc_prop(e, "line");
    PStr *m = to_str(&msg), *f = to_str(&file);
    Buf b = {0};
    buf_puts(&b, e->cls->name->s);
    if (m->len) {
      buf_puts(&b, ": ");
      buf_put(&b, m->s, m->len);
      /* the argument errors of a user function name the call site: php adds where the function is defined */
      if ((!strcmp(e->cls->name->s, "TypeError") || !strcmp(e->cls->name->s, "ArgumentCountError")) &&
          strstr(m->s, ", called in "))
        buf_puts(&b, " and defined");
    }
    buf_puts(&b, " in ");
    buf_put(&b, f->s, f->len);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ":%lld\nStack trace:\n#0 {main}", (long long)get_long(&line));
    buf_puts(&b, tmp);
    if (acc) {
      buf_puts(&b, "\n\nNext ");
      buf_put(&b, acc->s, acc->len);
    }
    acc = buf_str(&b);
    PV prev = exc_prop(e, "previous");
    e = prev.tag == PHP_OBJECT ? obj(&prev) : NULL;
  }
  return acc;
}

/* register_shutdown_function's callables, with their arguments */
typedef struct {
  PV fn;
  PV *args;
  int nargs;
} ShutdownFn;
static ShutdownFn *shutdown_fns;
static int nshutdown_fns, capshutdown_fns;

void phprt_register_shutdown(const PV *fn, PV *args, int nargs) {
  if (nshutdown_fns == capshutdown_fns) {
    capshutdown_fns = capshutdown_fns ? capshutdown_fns * 2 : 8;
    shutdown_fns = realloc(shutdown_fns, sizeof(ShutdownFn) * (size_t)capshutdown_fns);
  }
  ShutdownFn *s = &shutdown_fns[nshutdown_fns++];
  s->fn = pv_copy(fn);
  s->nargs = nargs;
  s->args = xalloc(sizeof(PV) * (size_t)(nargs ? nargs : 1));
  for (int i = 0; i < nargs; i++) s->args[i] = pv_copy(&args[i]);
}

/* The shutdown functions, in order (one registered by another runs too), each once. */
void phprt_shutdown_functions(void) {
  static int next;
  while (next < nshutdown_fns) {
    ShutdownFn *s = &shutdown_fns[next++];
    PCall c;
    PV r = {0};
    phprt_resolve_callable(&c, &s->fn);
    phprt_call(&c, &r, s->args, s->nargs);
  }
}

/* The end of the program (the entry file's end, or exit): the shutdown functions, then the destructors. */
static void destruct(PObj *o) {
  if (o->destructed) return;
  o->destructed = 1;
  PV r = {0};
  call_method(o->cls->dtor, o, o->cls, &r, NULL, 0);
}

void phprt_shutdown(void) {
  static int64_t next;
  static int globals_done;
  phprt_shutdown_functions();
  if (!globals_done && ndtor_objs) {
    /* php destroys the global variables first, the last one first */
    globals_done = 1;
    PArr *g = globals_table();
    for (int64_t e = g->n; e-- > 0;) {
      if (g->vals[e].tag == PHP_UNDEF) continue;
      const PV *v = deref(&g->vals[e]);
      if (v->tag == PHP_OBJECT && obj(v)->cls->dtor) destruct(obj(v));
    }
  }
  while (next < ndtor_objs) destruct(dtor_objs[next++]);
  phprt_ob_end_all();
  phprt_session_shutdown();
}

static void m_exc_tostring(PV *ret, PV *args, int nargs, PObj *self, PClass *called);

static void uncaught(PObj *o) {
  if (phprt_user_exception(o)) {
    phprt_shutdown_functions();
    phprt_ob_end_all();
    phprt_session_shutdown();
    fflush(stdout);
    exit(255);
  }
  fflush(stdout);
  PStr *s;
  if (o->cls->tostring && o->cls->tostring->fn != m_exc_tostring) {
    /* a user __toString is used for the message, as php does */
    s = obj_to_str(o);
  } else {
    s = exception_string(o);
  }
  PV file = exc_prop(o, "file"), line = exc_prop(o, "line");
  fprintf(stderr, "PHP Fatal error:  Uncaught %s\n  thrown in %s on line %lld\n", s->s, to_str(&file)->s,
          (long long)get_long(&line));
  /* php runs the shutdown functions after a fatal error, but no destructor */
  phprt_shutdown_functions();
  phprt_ob_end_all();
  phprt_session_shutdown();
  fflush(stdout);
  exit(255);
}

void phprt_throw(const PV *v0) {
  const PV *v = deref(v0);
  if (v->tag != PHP_OBJECT) phprt_fatal("Error", "Can only throw objects");
  if (!instance_of_class(obj(v)->cls, lookup_class("Throwable", 9)))
    phprt_fatal("Error", "Cannot throw objects that do not implement Throwable");
  cur_exc = *v;
  if (nhandlers == 0) uncaught(obj(v));
  phprt_silence = handler_silence[nhandlers - 1];
  nmguards = handler_guards[nhandlers - 1];
  longjmp(handlers[--nhandlers], 1);
}

void phprt_throw_new(const char *cls, const char *msg) {
  PClass *c = lookup_class(cls, (int64_t)strlen(cls));
  PObj *o = new_obj(c);
  set_pstr(arr_set_cstr(o->props, "message"), cstr(msg));
  PV v = {0};
  set_pobj(&v, o);
  phprt_throw(&v);
  __builtin_unreachable();
}

void phprt_fatal(const char *kind, const char *msg) { phprt_throw_new(kind, msg); }

int phprt_exc_is(const char *cls) {
  PClass *c = lookup_class(cls, (int64_t)strlen(cls));
  return c && instance_of_class(obj(&cur_exc)->cls, c);
}

void phprt_exc_take(PV *dst) {
  phprt_assign(dst, &cur_exc);
  set_null(&cur_exc);
}

void phprt_rethrow(const PV *v) { phprt_throw(v); }

void phprt_match_error(const PV *v0) {
  const PV *v = deref(v0);
  char buf[128];
  switch (v->tag) {
    case PHP_LONG: fatalf("UnhandledMatchError", "Unhandled match case %lld", (long long)v->v);
    case PHP_DOUBLE: fmt_double(dbl(v), 17, 1, buf); fatalf("UnhandledMatchError", "Unhandled match case %s", buf);
    case PHP_STRING: {
      PStr *s = str(v);
      Buf b = {0};
      buf_puts(&b, "Unhandled match case '");
      for (int64_t i = 0; i < s->len && i < 15; i++) {
        if (s->s[i] == '\'' || s->s[i] == '\\') buf_put(&b, "\\", 1);
        buf_put(&b, &s->s[i], 1);
      }
      if (s->len > 15) buf_puts(&b, "...");
      buf_puts(&b, "'");
      phprt_fatal("UnhandledMatchError", buf_str(&b)->s);
    }
    case PHP_NULL: phprt_fatal("UnhandledMatchError", "Unhandled match case NULL");
    case PHP_TRUE: phprt_fatal("UnhandledMatchError", "Unhandled match case true");
    case PHP_FALSE: phprt_fatal("UnhandledMatchError", "Unhandled match case false");
    default: fatalf("UnhandledMatchError", "Unhandled match case of type %s", type_name(v));
  }
}

/* ---------------------------------------------------------------- builtin classes */

static PV *this_prop(PObj *self, const char *name) {
  int64_t e = arr_find_cstr(self->props, name);
  return e < 0 ? arr_set_cstr(self->props, name) : &self->props->vals[e];
}

static void m_exc_construct(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)called;
  const char *cn = self->cls->name->s;
  if (nargs > 0) {
    const PV *m = deref(&args[0]);
    if (m->tag != PHP_STRING && (phprt_strict || m->tag == PHP_ARRAY || m->tag == PHP_OBJECT || m->tag == PHP_NULL))
      fatalf("TypeError", "%s::__construct(): Argument #1 ($message) must be of type string, %s given", cn, type_name(m));
    set_pstr(this_prop(self, "message"), to_str(m));
  }
  if (nargs > 1) {
    const PV *c = deref(&args[1]);
    if (c->tag != PHP_LONG && (phprt_strict || c->tag == PHP_ARRAY || c->tag == PHP_OBJECT || c->tag == PHP_NULL))
      fatalf("TypeError", "%s::__construct(): Argument #2 ($code) must be of type int, %s given", cn, type_name(c));
    set_long(this_prop(self, "code"), get_long(c));
  }
  if (nargs > 2) {
    const PV *p = deref(&args[2]);
    if (p->tag != PHP_NULL && !(p->tag == PHP_OBJECT && instance_of_class(obj(p)->cls, lookup_class("Throwable", 9))))
      fatalf("TypeError", "%s::__construct(): Argument #3 ($previous) must be of type ?Throwable, %s given", cn, type_name(p));
    *this_prop(self, "previous") = *p;
  }
  set_null(ret);
}

#define GETTER(fname, prop)                                                              \
  static void fname(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {          \
    (void)args, (void)nargs, (void)called;                                               \
    phprt_copy(ret, this_prop(self, prop));                                              \
  }
GETTER(m_exc_getmessage, "message")
GETTER(m_exc_getcode, "code")
GETTER(m_exc_getprevious, "previous")
GETTER(m_exc_getfile, "file")
GETTER(m_exc_getline, "line")
GETTER(m_exc_gettrace, "trace")
GETTER(m_errexc_getseverity, "severity")

/* ErrorException::__construct($message, $code, $severity, $filename, $line, $previous) */
static void m_errexc_construct(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  PV base[3];
  int nb = nargs < 2 ? nargs : 2;
  for (int i = 0; i < nb; i++) base[i] = args[i];
  if (nargs > 5) base[nb++] = args[5];
  m_exc_construct(ret, base, nb, self, called);
  if (nargs > 2) set_long(this_prop(self, "severity"), get_long(deref(&args[2])));
  if (nargs > 3 && deref(&args[3])->tag != PHP_NULL) set_pstr(this_prop(self, "file"), to_str(deref(&args[3])));
  if (nargs > 4 && deref(&args[4])->tag != PHP_NULL) set_long(this_prop(self, "line"), get_long(deref(&args[4])));
}

static void m_exc_gettraceasstring(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)self, (void)called;
  set_pstr(ret, cstr("#0 {main}"));
}

static void m_exc_tostring(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)called;
  set_pstr(ret, exception_string(self));
}

static void m_enum_cases(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)self;
  PArr *a = new_arr(called->cases->n + 1);
  for (int64_t e = 0; e < called->cases->n; e++) *arr_append(a) = called->cases->vals[e];
  set_parr(ret, a);
}

static void enum_from(PV *ret, PV *args, int nargs, PClass *called, int try_) {
  if (nargs < 1) fatalf("ArgumentCountError", "%s::%s() expects exactly 1 argument, 0 given", called->name->s, try_ ? "tryFrom" : "from");
  const PV *v = deref(&args[0]);
  for (int64_t e = 0; e < called->cases->n; e++) {
    PObj *c = obj(&called->cases->vals[e]);
    PV cv = exc_prop(c, "value");
    if (compare(&cv, v) == 0 && (cv.tag == v->tag || (cv.tag == PHP_LONG && v->tag == PHP_STRING))) {
      set_pobj(ret, c);
      return;
    }
  }
  if (try_) {
    set_null(ret);
    return;
  }
  PV first = called->cases->n ? exc_prop(obj(&called->cases->vals[0]), "value") : phprt_null_value;
  if (first.tag == PHP_STRING) fatalf("ValueError", "\"%s\" is not a valid backing value for enum %s", to_str(v)->s, called->name->s);
  fatalf("ValueError", "%s is not a valid backing value for enum %s", to_str(v)->s, called->name->s);
}
static void m_enum_from(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)self;
  enum_from(ret, args, nargs, called, 0);
}
static void m_enum_tryfrom(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)self;
  enum_from(ret, args, nargs, called, 1);
}

/* An enum gets cases() (and from()/tryFrom() when backed): called by the front end after its cases. */
void phprt_enum_methods(PClass *c, int backed) {
  phprt_class_method(c, "cases", m_enum_cases, PHPM_PUBLIC | PHPM_STATIC, 0, NULL);
  if (backed) {
    phprt_class_method(c, "from", m_enum_from, PHPM_PUBLIC | PHPM_STATIC, 0, NULL);
    phprt_class_method(c, "tryFrom", m_enum_tryfrom, PHPM_PUBLIC | PHPM_STATIC, 0, NULL);
  }
}

static PClass *builtin_class(const char *name, const char *parent, int flags) {
  PClass *c = phprt_class_begin(name, parent, flags);
  return c;
}

static void throwable_class(const char *name, const char *parent) {
  PClass *c = builtin_class(name, parent, 0);
  if (!parent) {
    c->native = 2;
    phprt_class_iface(c, "Throwable");
    phprt_class_prop(c, "message", PHPM_PROTECTED, NULL);
    phprt_class_prop(c, "string", PHPM_PRIVATE, "string");
    phprt_class_prop(c, "code", PHPM_PROTECTED, NULL);
    phprt_class_prop(c, "file", PHPM_PROTECTED, "string");
    phprt_class_prop(c, "line", PHPM_PROTECTED, "int");
    phprt_class_prop(c, "trace", PHPM_PRIVATE, "array");
    phprt_class_prop(c, "previous", PHPM_PRIVATE, "?Throwable");
    phprt_class_method(c, "__construct", m_exc_construct, PHPM_PUBLIC, 0, NULL);
    phprt_class_method(c, "getMessage", m_exc_getmessage, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
    phprt_class_method(c, "getCode", m_exc_getcode, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
    phprt_class_method(c, "getPrevious", m_exc_getprevious, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
    phprt_class_method(c, "getFile", m_exc_getfile, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
    phprt_class_method(c, "getLine", m_exc_getline, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
    phprt_class_method(c, "getTrace", m_exc_gettrace, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
    phprt_class_method(c, "getTraceAsString", m_exc_gettraceasstring, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
    phprt_class_method(c, "__toString", m_exc_tostring, PHPM_PUBLIC, 0, NULL);
  }
  int errexc = !strcmp(name, "ErrorException");
  if (errexc) {
    phprt_class_prop(c, "severity", PHPM_PROTECTED, "int");
    phprt_class_method(c, "__construct", m_errexc_construct, PHPM_PUBLIC, 0, NULL);
    phprt_class_method(c, "getSeverity", m_errexc_getseverity, PHPM_PUBLIC | PHPM_FINAL, 0, NULL);
  }
  phprt_class_end(c);
  if (errexc) {
    PV one = {0};
    set_long(&one, 1);
    phprt_class_prop_default(c, "severity", &one);
  }
  if (!parent) {
    PV v = {0};
    set_pstr(&v, cstr(""));
    phprt_class_prop_default(c, "message", &v);
    phprt_class_prop_default(c, "string", &v);
    phprt_class_prop_default(c, "file", &v);
    set_long(&v, 0);
    phprt_class_prop_default(c, "code", &v);
    phprt_class_prop_default(c, "line", &v);
    set_parr(&v, new_arr(1));
    phprt_class_prop_default(c, "trace", &v);
    set_null(&v);
    phprt_class_prop_default(c, "previous", &v);
  }
}

static void iface(const char *name, const char *parent, const char **methods) {
  PClass *c = builtin_class(name, NULL, PHPCLASS_INTERFACE);
  if (parent) phprt_class_iface(c, parent);
  for (; methods && *methods; methods++) phprt_class_method(c, *methods, NULL, PHPM_PUBLIC | PHPM_ABSTRACT, 0, NULL);
  phprt_class_end(c);
}

static void init_builtins(void) {
  if (classes) return;
  classes = new_arr(64);
  iface("Stringable", NULL, (const char *[]){"__toString", NULL});
  iface("Traversable", NULL, NULL);
  iface("Iterator", "Traversable", (const char *[]){"current", "next", "key", "valid", "rewind", NULL});
  iface("IteratorAggregate", "Traversable", (const char *[]){"getIterator", NULL});
  iface("ArrayAccess", NULL, (const char *[]){"offsetExists", "offsetGet", "offsetSet", "offsetUnset", NULL});
  iface("Countable", NULL, (const char *[]){"count", NULL});
  iface("JsonSerializable", NULL, (const char *[]){"jsonSerialize", NULL});
  iface("Serializable", NULL, (const char *[]){"serialize", "unserialize", NULL});
  iface("UnitEnum", NULL, NULL);
  iface("BackedEnum", "UnitEnum", NULL);
  iface("Throwable", "Stringable", NULL);
  PClass *std = builtin_class("stdClass", NULL, 0);
  phprt_class_end(std);
  PClass *clo = builtin_class("Closure", NULL, PHPCLASS_FINAL);
  clo->native = 1;
  phprt_class_method(clo, "call", m_closure_call, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(clo, "bindTo", m_closure_bindto, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(clo, "bind", m_closure_bind, PHPM_PUBLIC | PHPM_STATIC, 0, NULL);
  phprt_class_method(clo, "fromCallable", m_closure_fromcallable, PHPM_PUBLIC | PHPM_STATIC, 0, NULL);
  phprt_class_method(clo, "__invoke", m_closure_invoke, PHPM_PUBLIC, 0, NULL);
  phprt_class_end(clo);
  phprt_closure_class = clo;
  init_generator_class();
  static const char *tree[][2] = {
      {"Exception", NULL},
      {"Error", NULL},
      {"ErrorException", "Exception"},
      {"TypeError", "Error"},
      {"ValueError", "Error"},
      {"ArithmeticError", "Error"},
      {"DivisionByZeroError", "ArithmeticError"},
      {"ArgumentCountError", "TypeError"},
      {"AssertionError", "Error"},
      {"UnhandledMatchError", "Error"},
      {"RuntimeException", "Exception"},
      {"LogicException", "Exception"},
      {"InvalidArgumentException", "LogicException"},
      {"DomainException", "LogicException"},
      {"LengthException", "LogicException"},
      {"OutOfRangeException", "LogicException"},
      {"BadFunctionCallException", "LogicException"},
      {"BadMethodCallException", "BadFunctionCallException"},
      {"OutOfBoundsException", "RuntimeException"},
      {"OverflowException", "RuntimeException"},
      {"RangeException", "RuntimeException"},
      {"UnderflowException", "RuntimeException"},
      {"UnexpectedValueException", "RuntimeException"},
      {"JsonException", "Exception"},
  };
  for (size_t i = 0; i < sizeof tree / sizeof tree[0]; i++) throwable_class(tree[i][0], tree[i][1]);
}

/* PHP's predefined constants (php_constants.inc), for constant() and defined(). */
static void init_constants(void) {
  if (!constants) constants = new_arr(1024);
  PV v = {0};
#define L(x) set_long(&v, (x))
#define D(x) set_double(&v, (x))
#define S(x) set_pstr(&v, new_str(x, (int64_t)sizeof(x) - 1))
#define B(x) set_bool(&v, (x))
#define N(x) set_null(&v)
#define CONST(name, kind, x) \
  kind(x);                   \
  *arr_set_cstr(constants, name) = v;
#include "../php_constants.inc"
#undef CONST
#undef L
#undef D
#undef S
#undef B
#undef N
}

/* The global variable NAME (a request's superglobals) and PHP_SAPI, for the --serve mode (phprt_http.inc). */
PV *phprt_global_slot(const char *name) { return W(symtab_entry(globals_table(), name)); }
void phprt_set_sapi(const char *sapi) { set_pstr(arr_set_cstr(constants, "PHP_SAPI"), cstr(sapi)); }

void phprt_init(void) {
  init_builtins();
  init_constants();
  phprt_init_std_streams();
}

#include "phprt_gen.inc"
#include "phprt_fiber.inc"
#include "phprt_reflect.inc"
