/* The Lua runtime's collector (tests/lua54bc/runtime/lua54rt.c), on its own and on MMTk (-DLUA54RT_GC_MMTK=1,
 * tools/mmtk-mrbbc): tables and strings made and dropped, weak values, weak keys and ephemerons, finalizers and the
 * objects they resurrect, and an object that only a C local refers to (the conservative scan of the C stack). It runs
 * as the main function of a chunk would, with the Lua stack's registers (base) as its precise roots; it needs no Lua
 * interpreter. Each check prints its line; the last line is "gc_test: ok" when they all hold.
 *   cc -DLUA54RT_GC_MMTK=1 gc_test.c libmmtk_mrbbc.a -lpthread -ldl -lm -latomic */
#include "../runtime/lua54rt.c"

static int failures = 0;

static void check(int cond, const char *what) {
  printf("%s: %s\n", what, cond ? "ok" : "FAIL");
  if (!cond) failures++;
}

static LV int_value(int64_t i) {
  LV v;
  v.tag = TAG_INT;
  v.v.i = i;
  return v;
}

static LV str_value(const char *s) { return make_str(s, strlen(s)); }

static void tset_int(LV *t, int64_t k, LV v) {
  LV key = int_value(k);
  raw_set((Table *)t->v.p, &key, &v);
}

static LV tget_int(LV *t, int64_t k) {
  LV key = int_value(k);
  return raw_get((Table *)t->v.p, &key);
}

static void tset_str(LV *t, const char *k, LV v) {
  LV key = str_value(k);
  raw_set((Table *)t->v.p, &key, &v);
}

/* The entries of t with a value (the array part and the hash part). */
static int count_entries(LV *t) {
  Table *tab = (Table *)t->v.p;
  int n = 0;
  unsigned int asize = realasize(tab);
  for (unsigned int i = 0; i < asize; ++i) n += tab->array[i].tag != TAG_NIL;
  if (!table_isdummy(tab)) {
    for (size_t i = 0; i < node_count(tab); ++i) n += tab->node[i].val.tag != TAG_NIL;
  }
  return n;
}

static void set_meta(LV *t, LV *mt) {
  LV args[2] = {*t, *mt}, out[1];
  host_setmetatable(out, args, 2);
}

/* collectgarbage("collect"), with its argument off the Lua stack (so the whole stack is a root). The stack below the
   caller is zeroed first, as the lowered code's call to collectgarbage does, so that the frames of the setup functions
   that returned leave no address to the conservative scan. */
static void __attribute__((noinline)) collect(void) {
  scrub_stack();
  LV args[1], out[1];
  args[0] = str_value("collect");
  host_collectgarbage(out, args, 1);
}

static double count_kb(void) {
  LV args[1], out[1];
  args[0] = str_value("count");
  host_collectgarbage(out, args, 1);
  return out[0].v.n;
}

/* the finalizer: counts its calls and keeps its argument in the global finalized (base[9]) */
static LV *g_base;
static int fin_calls = 0;
static int fin_fn(LV *out, LV *args, int nargs) {
  (void)out;
  fin_calls++;
  if (nargs >= 1) g_base[9] = args[0];
  return 0;
}

/* garbage: n tables, each with a string, none kept */
static void __attribute__((noinline)) make_garbage(int n) {
  for (int i = 0; i < n; ++i) {
    LV t;
    char buf[32];
    lua54rt_newtable(&t, 0, 4);
    snprintf(buf, sizeof buf, "garbage %d", i);
    tset_int(&t, 1, str_value(buf));
  }
}

static void __attribute__((noinline)) keep_in_c_local(void) {
  /* a table that only this frame's local refers to: the conservative scan of the C stack keeps it */
  volatile LV local;
  LV t;
  lua54rt_newtable(&t, 0, 4);
  tset_int(&t, 1, str_value("held by a C local"));
  local = t;
  make_garbage(20000);
  collect();
  make_garbage(20000);
  LV again = local;
  LV v = tget_int(&again, 1);
  check(v.tag == TAG_STR && strcmp(((LString *)v.v.p)->bytes, "held by a C local") == 0,
        "a table held by a C local survives");
}

static void __attribute__((noinline)) setup_ephemerons(LV *base) {
  LV key1, val1, inner, key2, val2;
  lua54rt_newtable(&key1, 0, 0);
  base[6] = key1;
  lua54rt_newtable(&val1, 0, 0);
  lua54rt_newtable(&inner, 0, 0);
  tset_int(&inner, 1, str_value("reached through a live ephemeron"));
  tset_int(&val1, 1, inner);
  raw_set((Table *)base[5].v.p, &key1, &val1);
  lua54rt_newtable(&key2, 0, 0);
  lua54rt_newtable(&val2, 0, 0);
  tset_int(&val2, 1, key2);   /* the value refers to its own key */
  raw_set((Table *)base[5].v.p, &key2, &val2);
}

static void __attribute__((noinline)) setup_finalized(LV *base) {
  LV obj, payload;
  lua54rt_newtable(&obj, 0, 0);
  lua54rt_newtable(&payload, 0, 0);
  tset_int(&payload, 1, str_value("kept by a finalized object"));
  tset_int(&obj, 1, payload);
  set_meta(&obj, &base[7]);
  tset_int(&base[2], 4, obj);   /* a weak value too: cleared before the object is resurrected */
}

static void test_main(LV *ret, LV *base, void *cl) {
  (void)ret;
  (void)cl;
  g_base = base;
  for (int i = 0; i < 16; ++i) base[i].tag = TAG_NIL;

  /* 1. a chain of 1000 tables in base[0], with garbage between them */
  for (int i = 0; i < 1000; ++i) {
    LV t;
    lua54rt_newtable(&t, 0, 2);
    tset_int(&t, 1, base[0]);
    tset_int(&t, 2, int_value(i));
    base[0] = t;
    make_garbage(50);
  }
  collect();
  int n = 0, ordered = 1;
  for (LV t = base[0]; t.tag == TAG_TABLE; t = tget_int(&t, 1)) {
    if (tget_int(&t, 2).v.i != 999 - n) ordered = 0;
    n++;
  }
  check(n == 1000 && ordered, "a chain of 1000 tables survives the garbage between them");

  /* 2. weak values: the unreferenced table goes, the referenced one and the string stay */
  LV mt, wv;
  lua54rt_newtable(&mt, 0, 0);
  tset_str(&mt, "__mode", str_value("v"));
  base[1] = mt;
  lua54rt_newtable(&wv, 0, 0);
  base[2] = wv;
  set_meta(&base[2], &base[1]);
  {
    LV dropped, kept;
    lua54rt_newtable(&dropped, 0, 0);
    tset_int(&base[2], 1, dropped);
    lua54rt_newtable(&kept, 0, 0);
    base[3] = kept;
    tset_int(&base[2], 2, kept);
    tset_int(&base[2], 3, str_value("a string is never cleared"));
  }
  make_garbage(1000);
  collect();
  check(tget_int(&base[2], 1).tag == TAG_NIL, "a weak value with no other reference is cleared");
  check(tget_int(&base[2], 2).tag == TAG_TABLE, "a weak value referenced elsewhere stays");
  check(tget_int(&base[2], 3).tag == TAG_STR, "a string weak value stays");

  /* 3. ephemerons: an entry whose value refers to its own key goes when nothing else refers to the key; an entry whose
        key is alive keeps its value, and that value's references, alive */
  LV mtk, wk;
  lua54rt_newtable(&mtk, 0, 0);
  tset_str(&mtk, "__mode", str_value("k"));
  base[4] = mtk;
  lua54rt_newtable(&wk, 0, 0);
  base[5] = wk;
  set_meta(&base[5], &base[4]);
  setup_ephemerons(base);
  make_garbage(1000);
  collect();
  check(count_entries(&base[5]) == 1, "an ephemeron whose key is only reachable from its value is cleared");
  {
    LV v = raw_get((Table *)base[5].v.p, &base[6]);
    LV inner = v.tag == TAG_TABLE ? tget_int(&v, 1) : v;
    LV s = inner.tag == TAG_TABLE ? tget_int(&inner, 1) : inner;
    check(s.tag == TAG_STR && strcmp(((LString *)s.v.p)->bytes, "reached through a live ephemeron") == 0,
          "a live key keeps its value and what the value refers to");
  }

  /* 4. finalizers: a dropped table with __gc is finalized once, resurrected with what it refers to, then collected */
  LV mtg, fin;
  lua54rt_newtable(&mtg, 0, 0);
  make_host(&fin, fin_fn);
  tset_str(&mtg, "__gc", fin);
  base[7] = mtg;
  setup_finalized(base);
  make_garbage(1000);
  collect();   /* runs the finalizer */
  check(fin_calls == 1, "a dropped table with __gc is finalized");
  check(tget_int(&base[2], 4).tag == TAG_NIL, "a weak value is cleared before its object is resurrected");
  {
    LV p = base[9].tag == TAG_TABLE ? tget_int(&base[9], 1) : base[9];
    LV s = p.tag == TAG_TABLE ? tget_int(&p, 1) : p;
    check(s.tag == TAG_STR && strcmp(((LString *)s.v.p)->bytes, "kept by a finalized object") == 0,
          "the finalized object and what it refers to are intact in the finalizer");
  }
  base[9].tag = TAG_NIL;
  collect();
  make_garbage(1000);
  collect();
  check(fin_calls == 1, "a finalized object is not finalized again");

  /* 5. the conservative scan of the C stack */
  keep_in_c_local();

  /* 6. the count falls back once the garbage is collected */
  make_garbage(20000);
  double before = count_kb();
  collect();
  double after = count_kb();
  check(after < before, "collectgarbage(\"count\") falls after a collection");

  /* the chain is still intact after all of it */
  n = 0;
  for (LV t = base[0]; t.tag == TAG_TABLE; t = tget_int(&t, 1)) n++;
  check(n == 1000, "the chain is intact at the end");
  lua54rt_nret = 0;
}

int main(void) {
  LV out[4];
  void *cl = lua54rt_make_main((void *)test_main, 1);
  lua54rt_run_main(cl, out, 4);
  lua54rt_close_state();
  printf("gc_test: %s\n", failures == 0 ? "ok" : "FAILED");
  return failures != 0;
}
