/* MariaDB Connector/C handles the MySQL protocol. mysqli.php owns the PHP objects and reporting mode. */
#include <mariadb/mysql.h>

typedef struct {
  MYSQL *db;
  int pending_result;
} MysqliConnection;

static PRes *mysqli_handle(const PV *v, const char *type) {
  if (v->tag != PHP_RESOURCE || strcmp(res_of(v)->type, type) || !res_of(v)->dir)
    fatalf("Error", "%s object is already closed", type);
  return res_of(v);
}

static const char *mysqli_text_arg(const PV *v, const char *fn) {
  PStr *s = to_str(v);
  if (memchr(s->s, '\0', s->len))
    fatalf("ValueError", "%s(): String arguments must not contain any null bytes", fn);
  return s->s;
}

static const char *mysqli_connect_arg(const PV *v) {
  return v->tag == PHP_NULL ? NULL : mysqli_text_arg(v, "mysqli_real_connect");
}

static void mysqli_count(PV *r, unsigned long long count) {
  if (count <= INT64_MAX) {
    set_long(r, (int64_t)count);
  } else {
    char text[32];
    snprintf(text, sizeof text, "%llu", count);
    set_pstr(r, cstr(text));
  }
}

static void mysqli_field(PV *r, const MYSQL_FIELD *f) {
  PArr *a = new_arr(13);
  set_pstr(arr_set_cstr(a, "name"), cstr(f->name));
  set_pstr(arr_set_cstr(a, "orgname"), cstr(f->org_name));
  set_pstr(arr_set_cstr(a, "table"), cstr(f->table));
  set_pstr(arr_set_cstr(a, "orgtable"), cstr(f->org_table));
  set_pstr(arr_set_cstr(a, "def"), cstr(f->def ? f->def : ""));
  set_pstr(arr_set_cstr(a, "db"), cstr(f->db));
  set_pstr(arr_set_cstr(a, "catalog"), cstr(f->catalog));
  set_long(arr_set_cstr(a, "max_length"), 0); /* mysqlnd's text result metadata */
  set_long(arr_set_cstr(a, "length"), f->length);
  set_long(arr_set_cstr(a, "charsetnr"), f->charsetnr);
  set_long(arr_set_cstr(a, "flags"), f->flags);
  set_long(arr_set_cstr(a, "type"), f->type);
  set_long(arr_set_cstr(a, "decimals"), f->decimals);
  set_parr(r, a);
}

static void mysqli_store(PV *r, MYSQL *db) {
  MYSQL_RES *result = mysql_store_result(db);
  if (result) phprt_new_res(r, NULL, result)->type = "mysqli_result";
  else set_bool(r, 0);
}

static int mysqli_builtin(PV *r, PV *args, int nargs) {
  const char *op = to_str(deref(&args[0]))->s;
#define ARG(i) deref(&args[i])
  if (!strcmp(op, "init")) {
    MYSQL *db = mysql_init(NULL);
    if (!db) fatalf("Error", "mysqli_init(): Failed to allocate a connection");
    unsigned int disabled = 0;
    if (mysql_options(db, MYSQL_OPT_LOCAL_INFILE, &disabled)) {
      mysql_close(db);
      fatalf("Error", "mysqli_init(): Failed to configure the connection");
    }
    MysqliConnection *conn = xalloc(sizeof *conn);
    *conn = (MysqliConnection){.db = db};
    phprt_new_res(r, NULL, conn)->type = "mysqli";
    return 1;
  }
  if (nargs < 2) fatalf("ArgumentCountError", "__phprt_mysqli(): missing handle");
  if (!strcmp(op, "free") || !strcmp(op, "row") || !strcmp(op, "fields") ||
      !strcmp(op, "field") || !strcmp(op, "num_fields") || !strcmp(op, "num_rows") ||
      !strcmp(op, "lengths") || !strcmp(op, "data_seek") || !strcmp(op, "field_seek") ||
      !strcmp(op, "field_tell") || !strcmp(op, "field_direct") || !strcmp(op, "column")) {
    PRes *handle = mysqli_handle(ARG(1), "mysqli_result");
    MYSQL_RES *result = handle->dir;
    if (!strcmp(op, "free")) {
      mysql_free_result(result);
      handle->dir = NULL;
      set_null(r);
    } else if (!strcmp(op, "num_fields")) {
      set_long(r, mysql_num_fields(result));
    } else if (!strcmp(op, "num_rows")) {
      mysqli_count(r, mysql_num_rows(result));
    } else if (!strcmp(op, "lengths")) {
      const unsigned long *lengths = mysql_fetch_lengths(result);
      if (lengths) {
        unsigned int n = mysql_num_fields(result);
        PArr *a = new_arr(n);
        for (unsigned int i = 0; i < n; i++) set_long(arr_append(a), lengths[i]);
        set_parr(r, a);
      } else set_bool(r, 0);
    } else if (!strcmp(op, "data_seek")) {
      if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing row offset");
      int64_t offset = get_long(ARG(2));
      int valid = offset >= 0 && (uint64_t)offset < mysql_num_rows(result);
      if (valid) mysql_data_seek(result, (uint64_t)offset);
      set_bool(r, valid);
    } else if (!strcmp(op, "field_seek")) {
      if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing field index");
      int64_t index = get_long(ARG(2));
      int valid = index >= 0 && (uint64_t)index < mysql_num_fields(result);
      if (valid) mysql_field_seek(result, (MYSQL_FIELD_OFFSET)index);
      set_bool(r, valid);
    } else if (!strcmp(op, "field_tell")) {
      set_long(r, mysql_field_tell(result));
    } else if (!strcmp(op, "field")) {
      MYSQL_FIELD *field = mysql_fetch_field(result);
      if (field) mysqli_field(r, field);
      else set_bool(r, 0);
    } else if (!strcmp(op, "field_direct")) {
      if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing field index");
      int64_t index = get_long(ARG(2));
      const MYSQL_FIELD *field = index >= 0 && (uint64_t)index < mysql_num_fields(result)
                                    ? mysql_fetch_field_direct(result, (unsigned int)index) : NULL;
      if (field) mysqli_field(r, field);
      else set_bool(r, 0);
    } else if (!strcmp(op, "column")) {
      if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing column index");
      int64_t index = get_long(ARG(2));
      if (index < 0 || (uint64_t)index >= mysql_num_fields(result))
        fatalf("ValueError", "__phprt_mysqli(): column index out of range");
      MYSQL_ROW row = mysql_fetch_row(result);
      if (!row) set_bool(r, 0);
      else if (!row[index]) set_null(r);
      else set_pstr(r, new_str(row[index], mysql_fetch_lengths(result)[index]));
    } else if (!strcmp(op, "fields")) {
      unsigned int n = mysql_num_fields(result);
      MYSQL_FIELD *fields = mysql_fetch_fields(result);
      PArr *a = new_arr(n);
      for (unsigned int i = 0; i < n; i++) mysqli_field(arr_append(a), &fields[i]);
      set_parr(r, a);
    } else {
      if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing fetch mode");
      MYSQL_ROW row = mysql_fetch_row(result);
      if (!row) {
        set_null(r);
        return 1;
      }
      const unsigned long *lengths = mysql_fetch_lengths(result);
      const MYSQL_FIELD *fields = mysql_fetch_fields(result);
      unsigned int n = mysql_num_fields(result);
      int mode = (int)get_long(ARG(2));
      PArr *a = new_arr(mode == 3 ? 2 * n : n);
      for (unsigned int i = 0; i < n; i++) {
        PV value = {0};
        if (row[i]) set_pstr(&value, new_str(row[i], lengths[i]));
        else set_null(&value);
        if (mode & 2) {
          PV key = {0};
          set_long(&key, i);
          *arr_lookup_w(a, &key) = value;
        }
        if (mode & 1) {
          PV name = {0};
          set_pstr(&name, new_str(fields[i].name, fields[i].name_length));
          PV key = norm_key(&name);
          *arr_lookup_w(a, &key) = value;
        }
      }
      set_parr(r, a);
    }
    return 1;
  }
  PRes *handle = mysqli_handle(ARG(1), "mysqli");
  MysqliConnection *conn = handle->dir;
  MYSQL *db = conn->db;
  if (!strcmp(op, "connect")) {
    if (nargs < 9) fatalf("ArgumentCountError", "__phprt_mysqli(): missing connection arguments");
    const char *host = mysqli_connect_arg(ARG(2)), *user = mysqli_connect_arg(ARG(3));
    const char *password = mysqli_connect_arg(ARG(4)), *database = mysqli_connect_arg(ARG(5));
    unsigned int port = (unsigned int)get_long(ARG(6));
    const char *socket = mysqli_connect_arg(ARG(7));
    unsigned long flags = (unsigned long)get_long(ARG(8));
    set_bool(r, mysql_real_connect(db, host, user, password, database, port, socket,
                                   flags & ~(unsigned long)CLIENT_LOCAL_FILES) != NULL);
  } else if (!strcmp(op, "close")) {
    mysql_close(db);
    free(conn);
    handle->dir = NULL;
    set_bool(r, 1);
  } else if (!strcmp(op, "query")) {
    if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing query");
    PStr *sql = to_str(ARG(2));
    if (!sql->len) fatalf("ValueError", "mysqli_query(): Argument #2 ($query) cannot be empty");
    if (mysql_real_query(db, sql->s, sql->len)) set_bool(r, 0);
    else if (!mysql_field_count(db)) set_bool(r, 1);
    else mysqli_store(r, db);
  } else if (!strcmp(op, "error")) {
    PArr *error = new_arr(3);
    set_long(arr_append(error), mysql_errno(db));
    set_pstr(arr_append(error), cstr(mysql_error(db)));
    set_pstr(arr_append(error), cstr(mysql_sqlstate(db)));
    set_parr(r, error);
  } else if (!strcmp(op, "affected_rows")) {
    unsigned long long count = mysql_affected_rows(db);
    if (count == (unsigned long long)-1) set_long(r, -1);
    else mysqli_count(r, count);
  } else if (!strcmp(op, "insert_id")) {
    mysqli_count(r, mysql_insert_id(db));
  } else if (!strcmp(op, "server_info")) {
    set_pstr(r, cstr(mysql_get_server_info(db)));
  } else if (!strcmp(op, "charset_name")) {
    set_pstr(r, cstr(mysql_character_set_name(db)));
  } else if (!strcmp(op, "charset")) {
    if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing charset");
    set_bool(r, mysql_set_character_set(db, mysqli_text_arg(ARG(2), "mysqli_set_charset")) == 0);
  } else if (!strcmp(op, "select_db")) {
    if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing database");
    set_bool(r, mysql_select_db(db, mysqli_text_arg(ARG(2), "mysqli_select_db")) == 0);
  } else if (!strcmp(op, "escape")) {
    if (nargs < 3) fatalf("ArgumentCountError", "__phprt_mysqli(): missing string");
    PStr *s = to_str(ARG(2));
    if (s->len > (PTRDIFF_MAX - 1) / 2)
      fatalf("ValueError", "mysqli_real_escape_string(): String is too long");
    char *buf = xalloc(2 * (size_t)s->len + 1);
    unsigned long len = mysql_real_escape_string(db, buf, s->s, s->len);
    if (len > 2 * (size_t)s->len) {
      free(buf);
      fatalf("Error", "mysqli_real_escape_string(): Could not escape string");
    }
    set_pstr(r, new_str(buf, len));
    free(buf);
  } else if (!strcmp(op, "more")) {
    set_bool(r, mysql_more_results(db));
  } else if (!strcmp(op, "next")) {
    int status = mysql_next_result(db);
    if (!status) conn->pending_result = mysql_field_count(db) != 0;
    set_bool(r, status == 0);
  } else if (!strcmp(op, "store")) {
    if (conn->pending_result) {
      mysqli_store(r, db);
      conn->pending_result = 0;
    } else set_bool(r, 0);
  } else {
    fatalf("Error", "__phprt_mysqli(): unknown operation %s", op);
  }
#undef ARG
  return 1;
}
