/* SQLite for PDO's sqlite driver (runtime/spl.php: PDO, PDOStatement): one builtin of the runtime's own,
 * __phprt_sqlite(OP, ...), over libsqlite3. A connection is a resource of type "pdo sqlite", a prepared statement one
 * of type "pdo sqlite stmt". The PHP side keeps PDO's rules (fetch modes, error modes, SQLSTATEs, messages); this
 * side only talks to SQLite:
 *   open(path, flags)              -> connection, or [code, message]
 *   close(db)
 *   prepare(db, sql)               -> statement, or false (error(db) tells why)
 *   exec(db, sql)                  -> true, or false
 *   bind(stmt, key, value, type)   key: a 1-based position or a name (":x" or "x"); type: PDO::PARAM_*; false on
 *                                     error (an unknown parameter is SQLite's error 25)
 *   step(stmt)                     -> the next row as a list, null when done, false on error
 *   reset(stmt), clear(stmt), finalize(stmt)
 *   columns(stmt)                  -> the column names
 *   decltypes(stmt)                -> [declared type or null, ...]
 *   types(stmt)                    -> the storage class of each column of the current row ("integer", "double", ...)
 *   params(stmt)                   -> the number of parameters
 *   readonly(stmt)                 -> whether the statement changes nothing
 *   error(db)                      -> [code, message]
 *   changes(db), last_id(db), autocommit(db), version(), busy_timeout(db, ms)
 *   function(db, name, callable, nargs, flags), aggregate(db, name, step, final, nargs), collation(db, name, callable)
 *                                  -> whether SQLite took it (PDO::sqliteCreateFunction and the like)
 * A PHP callback runs inside SQLite, so an exception must not unwind through it: the trampolines catch it, keep it
 * (sq_pending) and fail the SQL function; exec and step throw it again once SQLite has returned, as php does.
 */
#include <sqlite3.h>

static sqlite3 *sq_db(const PV *v) {
  const PV *x = deref(v);
  if (x->tag != PHP_RESOURCE || strcmp(res_of(x)->type, "pdo sqlite") || !res_of(x)->dir)
    phprt_fatal("Error", "PDO: the connection is closed");
  return res_of(x)->dir;
}

static sqlite3_stmt *sq_stmt(const PV *v) {
  const PV *x = deref(v);
  if (x->tag != PHP_RESOURCE || strcmp(res_of(x)->type, "pdo sqlite stmt") || !res_of(x)->dir)
    phprt_fatal("Error", "PDOStatement: the statement is closed");
  return res_of(x)->dir;
}

static void sq_error_pair(PV *r, int code, const char *msg) {
  PArr *a = new_arr(2);
  set_long(arr_append(a), code);
  set_pstr(arr_append(a), cstr(msg ? msg : ""));
  set_parr(r, a);
}

/* A column of the current row as PHP sees it: integers and floats natively (PHP 8.1), text and blobs as strings. */
static void sq_column(PV *dst, sqlite3_stmt *st, int i) {
  switch (sqlite3_column_type(st, i)) {
    case SQLITE_INTEGER: set_long(dst, sqlite3_column_int64(st, i)); break;
    case SQLITE_FLOAT: set_double(dst, sqlite3_column_double(st, i)); break;
    case SQLITE_NULL: set_null(dst); break;
    case SQLITE_BLOB: {
      const void *p = sqlite3_column_blob(st, i);
      set_pstr(dst, new_str(p, sqlite3_column_bytes(st, i)));
      break;
    }
    default: {
      const unsigned char *p = sqlite3_column_text(st, i);
      set_pstr(dst, new_str((const char *)p, sqlite3_column_bytes(st, i)));
    }
  }
}

/* ---- PHP callbacks as SQL functions */
typedef struct {
  PV fn, fin; /* the callable; for an aggregate, the step and the finalize callables */
} SqFn;
typedef struct { /* an aggregate's state for one group (sqlite3_aggregate_context) */
  PV *acc;
  int64_t rows;
} SqAgg;

static PV sq_pending;
static int sq_has_pending;

static void sq_value(PV *dst, sqlite3_value *v) {
  switch (sqlite3_value_type(v)) {
    case SQLITE_INTEGER: set_long(dst, sqlite3_value_int64(v)); break;
    case SQLITE_FLOAT: set_double(dst, sqlite3_value_double(v)); break;
    case SQLITE_NULL: set_null(dst); break;
    case SQLITE_BLOB: set_pstr(dst, new_str(sqlite3_value_blob(v), sqlite3_value_bytes(v))); break;
    default: set_pstr(dst, new_str((const char *)sqlite3_value_text(v), sqlite3_value_bytes(v)));
  }
}

/* The callback's return value as php gives it to SQLite: null, an integer, a float, else the value as a string. */
static void sq_result(sqlite3_context *ctx, const PV *v) {
  v = deref(v);
  switch (v->tag) {
    case PHP_NULL: case PHP_UNDEF: sqlite3_result_null(ctx); break;
    case PHP_LONG: sqlite3_result_int64(ctx, v->v); break;
    case PHP_DOUBLE: sqlite3_result_double(ctx, get_double(v)); break;
    default: {
      PStr *s = to_str(v);
      sqlite3_result_text64(ctx, s->s, (sqlite3_uint64)s->len, SQLITE_TRANSIENT, SQLITE_UTF8);
    }
  }
}

/* Calls FN(ARGS); 0 when it threw (the exception kept in sq_pending, the first one if several). */
static int sq_invoke(const PV *fn, PV *ret, PV *args, int n) {
  if (setjmp(*(jmp_buf *)phprt_try_push()) != 0) {
    PV e = {0};
    phprt_exc_take(&e);
    if (!sq_has_pending) {
      sq_pending = e;
      sq_has_pending = 1;
    }
    return 0;
  }
  PCall c;
  phprt_resolve_callable(&c, fn);
  memset(ret, 0, sizeof *ret);
  phprt_call(&c, ret, args, n);
  phprt_try_pop();
  return 1;
}

/* After SQLite returned: the exception a callback threw, thrown now. */
static void sq_rethrow(void) {
  if (!sq_has_pending) return;
  PV e = sq_pending;
  sq_has_pending = 0;
  memset(&sq_pending, 0, sizeof sq_pending);
  phprt_rethrow(&e);
}

static PV *sq_args(int lead, int argc, sqlite3_value **argv) {
  PV *a = xalloc(sizeof(PV) * (size_t)(lead + argc + 1));
  memset(a, 0, sizeof(PV) * (size_t)(lead + argc + 1));
  for (int i = 0; i < argc; i++) sq_value(&a[lead + i], argv[i]);
  return a;
}

static void sq_func(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  SqFn *f = sqlite3_user_data(ctx);
  PV *a = sq_args(0, argc, argv), ret;
  if (sq_invoke(&f->fn, &ret, a, argc)) sq_result(ctx, &ret);
  else sqlite3_result_error(ctx, "PHP callback threw an exception", -1);
  free(a);
}

static void sq_agg_step(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  SqFn *f = sqlite3_user_data(ctx);
  SqAgg *g = sqlite3_aggregate_context(ctx, sizeof(SqAgg));
  if (!g) { sqlite3_result_error_nomem(ctx); return; }
  if (!g->acc) {
    g->acc = xalloc(sizeof(PV));
    memset(g->acc, 0, sizeof(PV));
    set_null(g->acc);
  }
  PV *a = sq_args(2, argc, argv), ret;
  a[0] = pv_copy(g->acc);
  set_long(&a[1], ++g->rows);
  if (sq_invoke(&f->fn, &ret, a, argc + 2)) *g->acc = pv_copy(deref(&ret));
  else sqlite3_result_error(ctx, "PHP callback threw an exception", -1);
  free(a);
}

static void sq_agg_final(sqlite3_context *ctx) {
  SqFn *f = sqlite3_user_data(ctx);
  SqAgg *g = sqlite3_aggregate_context(ctx, 0);
  PV a[2] = {{0}}, ret;
  if (g && g->acc) a[0] = pv_copy(g->acc);
  else set_null(&a[0]);
  set_long(&a[1], (g ? g->rows : 0) + 1);
  if (sq_invoke(&f->fin, &ret, a, 2)) sq_result(ctx, &ret);
  else sqlite3_result_error(ctx, "PHP callback threw an exception", -1);
  if (g && g->acc) free(g->acc);
}

static int sq_collate(void *p, int na, const void *sa, int nb, const void *sb) {
  SqFn *f = p;
  PV a[2] = {{0}}, ret;
  set_pstr(&a[0], new_str(sa, na));
  set_pstr(&a[1], new_str(sb, nb));
  if (!sq_invoke(&f->fn, &ret, a, 2)) return 0;
  int64_t c = get_long(deref(&ret));
  return c < 0 ? -1 : c > 0;
}

static void sq_fn_free(void *p) { free(p); }

static int sqlite_builtin(PV *r, PV *args, int nargs) {
  PStr *op = to_str(deref(&args[0]));
  const char *o = op->s;
#define ARG(i) (nargs > (i) ? deref(&args[i]) : NULL)
  if (!strcmp(o, "open")) {
    PStr *path = to_str(ARG(1));
    int flags = nargs > 2 ? (int)get_long(ARG(2)) : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(phprt_fs(path->s), &db, flags | (strncmp(path->s, "file:", 5) ? 0 : SQLITE_OPEN_URI), NULL);
    if (rc != SQLITE_OK) {
      sq_error_pair(r, rc, db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
      if (db) sqlite3_close(db);
      return 1;
    }
    sqlite3_busy_timeout(db, 60000); /* PDO's default ATTR_TIMEOUT, 60 s */
    phprt_new_res(r, NULL, db)->type = "pdo sqlite";
    return 1;
  }
  if (!strcmp(o, "version")) {
    set_pstr(r, cstr(sqlite3_libversion()));
    return 1;
  }
  if (!strcmp(o, "close")) {
    const PV *x = ARG(1);
    if (x && x->tag == PHP_RESOURCE && res_of(x)->dir) {
      sqlite3_close_v2(res_of(x)->dir);
      res_of(x)->dir = NULL;
    }
    set_null(r);
    return 1;
  }
  if (!strcmp(o, "prepare")) {
    sqlite3 *db = sq_db(ARG(1));
    PStr *sql = to_str(ARG(2));
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(db, sql->s, (int)sql->len, &st, NULL);
    if (rc != SQLITE_OK) {
      set_bool(r, 0);
      return 1;
    }
    if (!st) { /* an empty statement (only a comment or white space) */
      rc = sqlite3_prepare_v2(db, "SELECT 1 WHERE 0", -1, &st, NULL);
      if (rc != SQLITE_OK) { set_bool(r, 0); return 1; }
    }
    phprt_new_res(r, NULL, st)->type = "pdo sqlite stmt";
    return 1;
  }
  if (!strcmp(o, "exec")) {
    sqlite3 *db = sq_db(ARG(1));
    PStr *sql = to_str(ARG(2));
    set_bool(r, sqlite3_exec(db, sql->s, NULL, NULL, NULL) == SQLITE_OK);
    sq_rethrow();
    return 1;
  }
  if (!strcmp(o, "error")) {
    sqlite3 *db = sq_db(ARG(1));
    sq_error_pair(r, sqlite3_errcode(db), sqlite3_errmsg(db));
    return 1;
  }
  if (!strcmp(o, "changes")) { set_long(r, sqlite3_changes(sq_db(ARG(1)))); return 1; }
  if (!strcmp(o, "last_id")) { set_long(r, sqlite3_last_insert_rowid(sq_db(ARG(1)))); return 1; }
  if (!strcmp(o, "autocommit")) { set_bool(r, sqlite3_get_autocommit(sq_db(ARG(1))) != 0); return 1; }
  if (!strcmp(o, "busy_timeout")) {
    set_bool(r, sqlite3_busy_timeout(sq_db(ARG(1)), (int)get_long(ARG(2))) == SQLITE_OK);
    return 1;
  }
  if (!strcmp(o, "bind")) {
    sqlite3_stmt *st = sq_stmt(ARG(1));
    const PV *key = ARG(2), *v = ARG(3);
    int type = nargs > 4 ? (int)get_long(ARG(4)) : 2;
    int idx;
    if (key->tag == PHP_LONG) {
      idx = (int)key->v;
    } else {
      PStr *k = to_str(key);
      if (k->len && (k->s[0] == ':' || k->s[0] == '@' || k->s[0] == '$')) idx = sqlite3_bind_parameter_index(st, k->s);
      else {
        char *n = xalloc((size_t)k->len + 2);
        n[0] = ':';
        memcpy(n + 1, k->s, (size_t)k->len + 1);
        idx = sqlite3_bind_parameter_index(st, n);
        free(n);
      }
    }
    /* an unknown parameter fails in sqlite3_bind_* with SQLITE_RANGE: "column index out of range", as in php */
    int rc;
    type &= 0xffff; /* without PDO::PARAM_INPUT_OUTPUT and the string flags */
    if (v->tag == PHP_NULL || v->tag == PHP_UNDEF || type == 0) rc = sqlite3_bind_null(st, idx);
    else if (type == 1 || type == 5) rc = sqlite3_bind_int64(st, idx, type == 5 ? phprt_truthy(v) : get_long(v));
    else if (type == 3) {
      PStr *s = to_str(v);
      rc = sqlite3_bind_blob64(st, idx, s->s, (sqlite3_uint64)s->len, SQLITE_TRANSIENT);
    } else if (v->tag == PHP_FALSE || v->tag == PHP_TRUE) {
      /* a bool as PARAM_STR is "1" or "" in php */
      rc = sqlite3_bind_text64(st, idx, v->tag == PHP_TRUE ? "1" : "", v->tag == PHP_TRUE, SQLITE_TRANSIENT, SQLITE_UTF8);
    } else {
      PStr *s = to_str(v);
      rc = sqlite3_bind_text64(st, idx, s->s, (sqlite3_uint64)s->len, SQLITE_TRANSIENT, SQLITE_UTF8);
    }
    set_bool(r, rc == SQLITE_OK);
    return 1;
  }
  if (!strcmp(o, "step")) {
    sqlite3_stmt *st = sq_stmt(ARG(1));
    int rc = sqlite3_step(st);
    if (sq_has_pending) {
      sqlite3_reset(st);
      sq_rethrow();
    }
    if (rc == SQLITE_DONE) {
      set_null(r);
    } else if (rc == SQLITE_ROW) {
      int n = sqlite3_column_count(st);
      PArr *a = new_arr(n);
      for (int i = 0; i < n; i++) sq_column(arr_append(a), st, i);
      set_parr(r, a);
    } else {
      set_bool(r, 0);
    }
    return 1;
  }
  if (!strcmp(o, "reset")) { sqlite3_reset(sq_stmt(ARG(1))); set_null(r); return 1; }
  if (!strcmp(o, "clear")) { sqlite3_clear_bindings(sq_stmt(ARG(1))); set_null(r); return 1; }
  if (!strcmp(o, "finalize")) {
    const PV *x = ARG(1);
    if (x && x->tag == PHP_RESOURCE && res_of(x)->dir) {
      sqlite3_finalize(res_of(x)->dir);
      res_of(x)->dir = NULL;
    }
    set_null(r);
    return 1;
  }
  if (!strcmp(o, "columns") || !strcmp(o, "decltypes") || !strcmp(o, "types")) {
    sqlite3_stmt *st = sq_stmt(ARG(1));
    int n = sqlite3_column_count(st);
    PArr *a = new_arr(n);
    for (int i = 0; i < n; i++) {
      PV *e = arr_append(a);
      if (o[0] == 'c') {
        const char *name = sqlite3_column_name(st, i);
        set_pstr(e, cstr(name ? name : ""));
      } else if (o[0] == 'd') {
        const char *t = sqlite3_column_decltype(st, i);
        if (t) set_pstr(e, cstr(t));
        else set_null(e);
      } else {
        static const char *names[] = {"", "integer", "double", "string", "blob", "null"};
        int t = sqlite3_column_type(st, i);
        set_pstr(e, cstr(t >= 1 && t <= 5 ? names[t] : "null"));
      }
    }
    set_parr(r, a);
    return 1;
  }
  if (!strcmp(o, "function") || !strcmp(o, "aggregate") || !strcmp(o, "collation")) {
    sqlite3 *db = sq_db(ARG(1));
    PStr *name = to_str(ARG(2));
    SqFn *f = xalloc(sizeof *f);
    memset(f, 0, sizeof *f);
    f->fn = pv_copy(ARG(3));
    int rc;
    if (o[0] == 'c') {
      rc = sqlite3_create_collation_v2(db, name->s, SQLITE_UTF8, f, sq_collate, sq_fn_free);
    } else if (o[0] == 'f') {
      int n = nargs > 4 ? (int)get_long(ARG(4)) : -1;
      int flags = nargs > 5 ? (int)get_long(ARG(5)) : 0;
      rc = sqlite3_create_function_v2(db, name->s, n, SQLITE_UTF8 | flags, f, sq_func, NULL, NULL, sq_fn_free);
    } else {
      f->fin = pv_copy(ARG(4));
      int n = nargs > 5 ? (int)get_long(ARG(5)) : -1;
      rc = sqlite3_create_function_v2(db, name->s, n, SQLITE_UTF8, f, NULL, sq_agg_step, sq_agg_final, sq_fn_free);
    }
    set_bool(r, rc == SQLITE_OK);
    return 1;
  }
  if (!strcmp(o, "params")) { set_long(r, sqlite3_bind_parameter_count(sq_stmt(ARG(1)))); return 1; }
  if (!strcmp(o, "readonly")) { set_bool(r, sqlite3_stmt_readonly(sq_stmt(ARG(1))) != 0); return 1; }
#undef ARG
  fatalf("Error", "__phprt_sqlite(): unknown operation %s", o);
  return 1;
}
