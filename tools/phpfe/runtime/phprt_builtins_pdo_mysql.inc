/* The PDO MySQL backend uses native prepared statements and buffered results. */
typedef struct {
  MYSQL *mysql;
  int refs;
  unsigned int errno_;
  PStr *message, *state;
  unsigned long long changes, insert_id;
} PdoMyDb;

typedef struct {
  MYSQL_STMT *stmt;
  PdoMyDb *db;
  PArr *names;
  MYSQL_BIND *params, *columns;
  int64_t *integers;
  unsigned char *bound;
  MYSQL_RES *metadata;
  unsigned long *lengths;
  my_bool *nulls;
  unsigned int ncolumns;
  int started;
} PdoMyStmt;

static void pdo_my_error(PdoMyDb *db, unsigned int code, const char *message, const char *state) {
  db->errno_ = code;
  db->message = cstr(message);
  db->state = cstr(state);
}

static void pdo_my_error_info(PV *out, unsigned int code, PStr *message, PStr *state) {
  PArr *info = new_arr(3);
  set_long(arr_append(info), code);
  set_pstr(arr_append(info), message);
  set_pstr(arr_append(info), state);
  set_parr(out, info);
}

static void pdo_my_db_error(PdoMyDb *db) {
  pdo_my_error(db, mysql_errno(db->mysql), mysql_error(db->mysql), mysql_sqlstate(db->mysql));
}

static void pdo_my_stmt_error(PdoMyStmt *s) {
  pdo_my_error(s->db, mysql_stmt_errno(s->stmt), mysql_stmt_error(s->stmt), mysql_stmt_sqlstate(s->stmt));
}

static void pdo_my_invalid_parameter(PdoMyDb *db) {
  pdo_my_error(db, 0, "number of bound variables does not match number of tokens", "HY093");
}

static void pdo_my_release_db(PdoMyDb *db) {
  if (--db->refs == 0) {
    mysql_close(db->mysql);
    free(db);
  }
}

static int pdo_my_name_char(unsigned char c) {
  return isascii(c) && (isalnum(c) || c == '_');
}

/* Scan SQL without interpreting text inside strings, quoted identifiers or comments. Named
 * parameters are rewritten to native '?' parameters, with the original names kept by position. */
static PStr *pdo_my_parameters(const PStr *sql, PArr *names, int *mixed, int backslash_escapes) {
  Buf out = {0};
  int named = 0, positional = 0;
  for (int64_t i = 0; i < sql->len;) {
    int64_t start = i;
    char c = sql->s[i++];
    char next = sql->s[i];
    if (c == '\'' || c == '"' || c == '`') {
      while (i < sql->len) {
        char byte = sql->s[i++];
        if (backslash_escapes && c != '`' && byte == '\\' && i < sql->len) {
          i++;
        } else if (byte == c) {
          if (sql->s[i] != c) break;
          i++;
        }
      }
    } else if (c == '#' || (c == '-' && next == '-' && (unsigned char)sql->s[i + 1] <= ' ')) {
      while (i < sql->len && sql->s[i] != '\n' && sql->s[i] != '\r') i++;
    } else if (c == '/' && next == '*') {
      i++;
      while (i < sql->len) {
        if (sql->s[i++] == '*' && sql->s[i] == '/') { i++; break; }
      }
    } else if (c == ':' && pdo_my_name_char((unsigned char)next) &&
               (start == 0 || sql->s[start - 1] != ':')) {
      while (i < sql->len && pdo_my_name_char((unsigned char)sql->s[i])) i++;
      set_pstr(arr_append(names), new_str(sql->s + start + 1, i - start - 1));
      named = 1;
      buf_put(&out, "?", 1);
      continue;
    } else if (c == '?') {
      set_null(arr_append(names));
      positional = 1;
    }
    buf_put(&out, sql->s + start, i - start);
  }
  *mixed = named && positional;
  return buf_str(&out);
}

static void pdo_my_clear_columns(PdoMyStmt *s) {
  if (s->metadata) mysql_free_result(s->metadata);
  s->metadata = NULL;
  free(s->columns);
  free(s->lengths);
  free(s->nulls);
  s->columns = NULL;
  s->lengths = NULL;
  s->nulls = NULL;
  s->ncolumns = 0;
}

static int pdo_my_stmt_start(PdoMyStmt *s) {
  PdoMyDb *db = s->db;
  size_t n = mysql_stmt_param_count(s->stmt);
  for (size_t i = 0; i < n; i++) {
    if (!s->bound[i]) {
      pdo_my_invalid_parameter(db);
      return 0;
    }
  }
  if ((n && mysql_stmt_bind_param(s->stmt, s->params)) || mysql_stmt_execute(s->stmt)) {
    pdo_my_stmt_error(s);
    return 0;
  }
  db->changes = mysql_stmt_affected_rows(s->stmt);
  db->insert_id = mysql_stmt_insert_id(s->stmt);
  pdo_my_clear_columns(s);
  s->ncolumns = mysql_stmt_field_count(s->stmt);
  if (s->ncolumns) {
    s->metadata = mysql_stmt_result_metadata(s->stmt);
    if (!s->metadata) {
      pdo_my_stmt_error(s);
      return 0;
    }
    s->columns = xalloc(sizeof(*s->columns) * s->ncolumns);
    s->lengths = xalloc(sizeof(*s->lengths) * s->ncolumns);
    s->nulls = xalloc(sizeof(*s->nulls) * s->ncolumns);
    for (unsigned int i = 0; i < s->ncolumns; i++) {
      s->columns[i] = (MYSQL_BIND){.buffer_type = MYSQL_TYPE_STRING,
                                  .length = &s->lengths[i], .is_null = &s->nulls[i]};
    }
    if (mysql_stmt_bind_result(s->stmt, s->columns) || mysql_stmt_store_result(s->stmt)) {
      pdo_my_stmt_error(s);
      return 0;
    }
  }
  pdo_my_error(db, 0, "", "00000");
  s->started = 1;
  return 1;
}

static int pdo_my_column(PV *out, PdoMyStmt *s, unsigned int i, const MYSQL_FIELD *field) {
  if (s->nulls[i]) {
    set_null(out);
    return 1;
  }
  unsigned long length = s->lengths[i];
  char *bytes = xalloc((size_t)length + 1);
  MYSQL_BIND col = {.buffer_type = MYSQL_TYPE_STRING, .buffer = bytes, .buffer_length = length};
  if (mysql_stmt_fetch_column(s->stmt, &col, i, 0)) {
    free(bytes);
    pdo_my_stmt_error(s);
    return 0;
  }
  bytes[length] = 0;
  switch (field->type) {
    case MYSQL_TYPE_TINY: case MYSQL_TYPE_SHORT: case MYSQL_TYPE_INT24:
    case MYSQL_TYPE_LONG: case MYSQL_TYPE_LONGLONG: case MYSQL_TYPE_YEAR: {
      errno = 0;
      long long number = strtoll(bytes, NULL, 10);
      if (!errno) { set_long(out, number); break; }
      set_pstr(out, new_str(bytes, length));
      break;
    }
    case MYSQL_TYPE_FLOAT: case MYSQL_TYPE_DOUBLE:
      set_double(out, strtod(bytes, NULL));
      break;
    default:
      set_pstr(out, new_str(bytes, length));
  }
  free(bytes);
  return 1;
}

static void pdo_my_fetch(PV *out, PdoMyStmt *s) {
  if (!s->ncolumns) {
    set_null(out);
    return;
  }
  int status = mysql_stmt_fetch(s->stmt);
  if (status == MYSQL_NO_DATA) {
    set_null(out);
    return;
  }
  if (status && status != MYSQL_DATA_TRUNCATED) {
    pdo_my_stmt_error(s);
    set_bool(out, 0);
    return;
  }
  PArr *row = new_arr(s->ncolumns);
  const MYSQL_FIELD *fields = mysql_fetch_fields(s->metadata);
  for (unsigned int i = 0; i < s->ncolumns; i++) {
    if (!pdo_my_column(arr_append(row), s, i, &fields[i])) {
      set_bool(out, 0);
      return;
    }
  }
  set_parr(out, row);
}

static void pdo_my_set_param(PdoMyStmt *s, size_t i, const PV *v, int type) {
  s->bound[i] = 1;
  MYSQL_BIND p = {0};
  if (v->tag == PHP_NULL || v->tag == PHP_UNDEF || type == 0) {
    p.buffer_type = MYSQL_TYPE_NULL;
  } else if (type == 1 || type == 5) {
    p.buffer_type = MYSQL_TYPE_LONGLONG;
    s->integers[i] = type == 5 ? phprt_truthy(v) : get_long(v);
    p.buffer = &s->integers[i];
  } else {
    PStr *str = to_str(v);
    p.buffer_type = type == 3 ? MYSQL_TYPE_BLOB : MYSQL_TYPE_STRING;
    p.buffer = str->s;
    p.buffer_length = (unsigned long)str->len;
  }
  s->params[i] = p;
}

static int pdo_my_bind(PdoMyStmt *s, const PV *key, const PV *v, int type) {
  size_t n = mysql_stmt_param_count(s->stmt);
  if (key->tag == PHP_LONG) {
    if (key->v <= 0 || (uint64_t)key->v > n) return 0;
    pdo_my_set_param(s, (size_t)key->v - 1, v, type);
    return 1;
  }
  const PStr *k = to_str(key);
  int64_t colon = k->s[0] == ':';
  size_t count = 0, index = 0;
  for (size_t i = 0; i < n; ++i) {
    const PV *name = &s->names->vals[i];
    if (name->tag == PHP_STRING && str(name)->len == k->len - colon &&
        !memcmp(str(name)->s, k->s + colon, k->len - colon)) {
      count++;
      index = i;
    }
  }
  if (count != 1) return 0;
  pdo_my_set_param(s, index, v, type);
  return 1;
}

static void pdo_my_prepare(PV *out, PdoMyDb *db, const PStr *sql) {
  PArr *names = new_arr(4);
  int mixed;
  PStr *rewritten = pdo_my_parameters(sql, names, &mixed,
    !(db->mysql->server_status & SERVER_STATUS_NO_BACKSLASH_ESCAPES));
  if (mixed) {
    pdo_my_error(db, 0, "mixed named and positional parameters", "HY093");
    set_bool(out, 0);
    return;
  }
  MYSQL_STMT *stmt = mysql_stmt_init(db->mysql);
  if (!stmt) {
    pdo_my_db_error(db);
    set_bool(out, 0);
    return;
  }
  if (mysql_stmt_prepare(stmt, rewritten->s, rewritten->len)) {
    pdo_my_error(db, mysql_stmt_errno(stmt), mysql_stmt_error(stmt), mysql_stmt_sqlstate(stmt));
    mysql_stmt_close(stmt);
    set_bool(out, 0);
    return;
  }
  size_t n = mysql_stmt_param_count(stmt);
  if (n != (size_t)names->n) {
    pdo_my_invalid_parameter(db);
    mysql_stmt_close(stmt);
    set_bool(out, 0);
    return;
  }
  PdoMyStmt *s = xalloc(sizeof *s);
  *s = (PdoMyStmt){
    .stmt = stmt, .db = db, .names = names,
    .params = xalloc(n * sizeof *s->params), .integers = xalloc(n * sizeof *s->integers),
    .bound = xalloc(n)
  };
  memset(s->bound, 0, n);
  db->refs++;
  phprt_new_res(out, NULL, s)->type = "pdo mysql stmt";
}

static const PV *pdo_my_option(const PV *options, const char *name) {
  if (!options || options->tag != PHP_ARRAY) return &phprt_null_value;
  int64_t i = arr_find_cstr(arr(options), name);
  return i < 0 ? &phprt_null_value : deref(&arr(options)->vals[i]);
}

static int pdo_my_configure(MYSQL *mysql, const PV *options) {
  unsigned int disabled = 0;
  if (mysql_options(mysql, MYSQL_OPT_LOCAL_INFILE, &disabled)) return 0;
  const PV *timeout = pdo_my_option(options, "timeout");
  if (timeout->tag != PHP_NULL) {
    unsigned int seconds = (unsigned int)get_long(timeout);
    if (mysql_options(mysql, MYSQL_OPT_CONNECT_TIMEOUT, &seconds)) return 0;
  }
  const char *charset = mysqli_connect_arg(pdo_my_option(options, "charset"));
  if (charset && mysql_options(mysql, MYSQL_SET_CHARSET_NAME, charset)) return 0;
  const char *init = mysqli_connect_arg(pdo_my_option(options, "init"));
  if (init && mysql_options(mysql, MYSQL_INIT_COMMAND, init)) return 0;
  const char *ssl_key = mysqli_connect_arg(pdo_my_option(options, "ssl_key"));
  const char *ssl_cert = mysqli_connect_arg(pdo_my_option(options, "ssl_cert"));
  const char *ssl_ca = mysqli_connect_arg(pdo_my_option(options, "ssl_ca"));
  const char *ssl_capath = mysqli_connect_arg(pdo_my_option(options, "ssl_capath"));
  const char *ssl_cipher = mysqli_connect_arg(pdo_my_option(options, "ssl_cipher"));
  if (ssl_key || ssl_cert || ssl_ca || ssl_capath || ssl_cipher) {
    my_bool enable = 1;
    if (mysql_ssl_set(mysql, ssl_key, ssl_cert, ssl_ca, ssl_capath, ssl_cipher) ||
        mysql_options(mysql, MYSQL_OPT_SSL_ENFORCE, &enable)) return 0;
  }
  const PV *verify = pdo_my_option(options, "ssl_verify");
  if (verify->tag != PHP_NULL) {
    my_bool enable = phprt_truthy(verify);
    if (mysql_options(mysql, MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &enable) ||
        (enable && mysql_options(mysql, MYSQL_OPT_SSL_ENFORCE, &enable))) return 0;
  }
  return 1;
}

static void pdo_my_open(PV *out, const PV *options) {
  const char *host = mysqli_connect_arg(pdo_my_option(options, "host"));
  const char *user = mysqli_connect_arg(pdo_my_option(options, "user"));
  const char *password = mysqli_connect_arg(pdo_my_option(options, "password"));
  const char *database = mysqli_connect_arg(pdo_my_option(options, "dbname"));
  const char *socket = mysqli_connect_arg(pdo_my_option(options, "unix_socket"));
  unsigned int port = (unsigned int)get_long(pdo_my_option(options, "port"));
  unsigned long flags = CLIENT_MULTI_RESULTS;
  if (phprt_truthy(pdo_my_option(options, "found_rows"))) flags |= CLIENT_FOUND_ROWS;
  if (phprt_truthy(pdo_my_option(options, "compress"))) flags |= CLIENT_COMPRESS;
  if (phprt_truthy(pdo_my_option(options, "ignore_space"))) flags |= CLIENT_IGNORE_SPACE;
  MYSQL *mysql = mysql_init(NULL);
  if (!mysql) fatalf("Error", "PDO: failed to allocate a MySQL connection");
  if (!pdo_my_configure(mysql, options) ||
      !mysql_real_connect(mysql, host, user, password, database, port, socket, flags)) {
    unsigned int code = mysql_errno(mysql);
    pdo_my_error_info(out, code, cstr(code ? mysql_error(mysql) : "Could not configure MySQL connection"),
                      cstr(code ? mysql_sqlstate(mysql) : "HY000"));
    mysql_close(mysql);
    return;
  }
  PdoMyDb *db = xalloc(sizeof *db);
  *db = (PdoMyDb){.mysql = mysql, .refs = 1};
  pdo_my_error(db, 0, "", "00000");
  phprt_new_res(out, NULL, db)->type = "pdo mysql";
}

static void pdo_my_run(PV *out, PdoMyDb *db, const PStr *query) {
  MYSQL *mysql = db->mysql;
  if (mysql_real_query(mysql, query->s, query->len)) {
    pdo_my_db_error(db);
    set_bool(out, 0);
    return;
  }
  db->changes = mysql_affected_rows(mysql);
  db->insert_id = mysql_insert_id(mysql);
  do {
    MYSQL_RES *result = mysql_store_result(mysql);
    if (result) mysql_free_result(result);
    else if (mysql_field_count(mysql)) {
      pdo_my_db_error(db);
      set_bool(out, 0);
      return;
    }
  } while (mysql_next_result(mysql) == 0);
  pdo_my_db_error(db);
  set_bool(out, db->errno_ == 0);
}

static void pdo_my_quote(PV *out, PdoMyDb *db, const PStr *input) {
  if (input->len > (PTRDIFF_MAX - 3) / 2) fatalf("ValueError", "PDO::quote(): String is too long");
  char *bytes = xalloc((size_t)input->len * 2 + 3);
  unsigned long len = mysql_real_escape_string(db->mysql, bytes + 1, input->s, input->len);
  if (len > (unsigned long)input->len * 2) set_bool(out, 0);
  else {
    bytes[0] = '\'';
    bytes[len + 1] = '\'';
    set_pstr(out, new_str(bytes, len + 2));
  }
  free(bytes);
}

static void pdo_my_column_meta(PV *out, const PdoMyStmt *s, int64_t index) {
  if (!s->metadata || index < 0 || (uint64_t)index >= s->ncolumns) {
    set_bool(out, 0);
    return;
  }

#define PDO_MYSQL_TYPE(name) [MYSQL_TYPE_##name] = #name
  static const char *const types[] = {
    PDO_MYSQL_TYPE(BIT), PDO_MYSQL_TYPE(BLOB), PDO_MYSQL_TYPE(DATE), PDO_MYSQL_TYPE(DATETIME),
    PDO_MYSQL_TYPE(DECIMAL), PDO_MYSQL_TYPE(DOUBLE), PDO_MYSQL_TYPE(ENUM), PDO_MYSQL_TYPE(FLOAT),
    PDO_MYSQL_TYPE(GEOMETRY), PDO_MYSQL_TYPE(INT24), PDO_MYSQL_TYPE(JSON), PDO_MYSQL_TYPE(LONG),
    PDO_MYSQL_TYPE(LONGLONG), PDO_MYSQL_TYPE(LONG_BLOB), PDO_MYSQL_TYPE(MEDIUM_BLOB),
    PDO_MYSQL_TYPE(NEWDATE), PDO_MYSQL_TYPE(NEWDECIMAL), PDO_MYSQL_TYPE(NULL), PDO_MYSQL_TYPE(SET),
    PDO_MYSQL_TYPE(SHORT), PDO_MYSQL_TYPE(STRING), PDO_MYSQL_TYPE(TIME), PDO_MYSQL_TYPE(TIMESTAMP),
    PDO_MYSQL_TYPE(TINY), PDO_MYSQL_TYPE(TINY_BLOB), PDO_MYSQL_TYPE(VAR_STRING), PDO_MYSQL_TYPE(YEAR),
  };
#undef PDO_MYSQL_TYPE
  static const struct { unsigned int mask; const char *name; } field_flags[] = {
    {NOT_NULL_FLAG, "not_null"}, {PRI_KEY_FLAG, "primary_key"}, {MULTIPLE_KEY_FLAG, "multiple_key"},
    {UNIQUE_KEY_FLAG, "unique_key"}, {BLOB_FLAG, "blob"},
  };

  const MYSQL_FIELD *field = &mysql_fetch_fields(s->metadata)[index];
  PArr *meta = new_arr(8);
  if (field->def) set_pstr(arr_set_cstr(meta, "mysql:def"), new_str(field->def, field->def_length));
  unsigned int type = field->type;
  if (type < sizeof types / sizeof *types && types[type])
    set_pstr(arr_set_cstr(meta, "native_type"), cstr(types[type]));

  int pdo_type = 2; /* PDO::PARAM_STR */
  switch (type) {
    case MYSQL_TYPE_BIT: case MYSQL_TYPE_YEAR: case MYSQL_TYPE_TINY: case MYSQL_TYPE_SHORT:
    case MYSQL_TYPE_INT24: case MYSQL_TYPE_LONG: case MYSQL_TYPE_LONGLONG:
      pdo_type = 1; /* PDO::PARAM_INT */
  }
  set_long(arr_set_cstr(meta, "pdo_type"), pdo_type);

  PArr *flags = new_arr(sizeof field_flags / sizeof *field_flags);
  for (size_t i = 0; i < sizeof field_flags / sizeof *field_flags; i++) {
    if (field->flags & field_flags[i].mask) set_pstr(arr_append(flags), cstr(field_flags[i].name));
  }
  set_parr(arr_set_cstr(meta, "flags"), flags);
  set_pstr(arr_set_cstr(meta, "table"), cstr(field->table ? field->table : ""));
  set_pstr(arr_set_cstr(meta, "name"), cstr(field->name));
  set_long(arr_set_cstr(meta, "len"), field->length);
  set_long(arr_set_cstr(meta, "precision"), field->decimals);
  set_parr(out, meta);
}

static int pdo_builtin(PV *out, PV *args, int nargs) {
  const char *op = to_str(deref(&args[0]))->s;
#define ARG(i) (nargs > (i) ? deref(&args[i]) : &phprt_null_value)
  if (!strcmp(op, "mysql_open")) {
    pdo_my_open(out, ARG(1));
    return 1;
  }
  const PV *value = ARG(1);
  if (value->tag != PHP_RESOURCE) return sqlite_builtin(out, args, nargs);
  PRes *handle = res_of(value);
  int db_handle = !strcmp(handle->type, "pdo mysql");
  if (!db_handle && strcmp(handle->type, "pdo mysql stmt")) return sqlite_builtin(out, args, nargs);
  if (!handle->dir) fatalf("Error", "PDO: the MySQL handle is closed");

  if (db_handle) {
    PdoMyDb *db = handle->dir;
    if (!strcmp(op, "close")) {
      pdo_my_release_db(db);
      handle->dir = NULL;
      set_null(out);
    } else if (!strcmp(op, "prepare")) {
      pdo_my_prepare(out, db, to_str(ARG(2)));
    } else if (!strcmp(op, "exec")) {
      pdo_my_run(out, db, to_str(ARG(2)));
    } else if (!strcmp(op, "error")) {
      pdo_my_error_info(out, db->errno_, db->message, db->state);
    } else if (!strcmp(op, "changes")) {
      mysqli_count(out, db->changes);
    } else if (!strcmp(op, "last_id")) {
      mysqli_count(out, db->insert_id);
    } else if (!strcmp(op, "autocommit")) {
      set_bool(out, (db->mysql->server_status & SERVER_STATUS_IN_TRANS) == 0);
    } else if (!strcmp(op, "autocommit_enabled")) {
      set_bool(out, (db->mysql->server_status & SERVER_STATUS_AUTOCOMMIT) != 0);
    } else if (!strcmp(op, "set_autocommit")) {
      set_bool(out, mysql_autocommit(db->mysql, phprt_truthy(ARG(2))) == 0);
      pdo_my_db_error(db);
    } else if (!strcmp(op, "version")) {
      set_pstr(out, cstr(mysql_get_server_info(db->mysql)));
    } else if (!strcmp(op, "client_version")) {
      set_pstr(out, cstr(mysql_get_client_info()));
    } else if (!strcmp(op, "connection_status")) {
      set_pstr(out, cstr(mysql_get_host_info(db->mysql)));
    } else if (!strcmp(op, "quote")) {
      pdo_my_quote(out, db, to_str(ARG(2)));
    } else fatalf("Error", "PDO: unsupported MySQL connection operation %s", op);
    return 1;
  }

  PdoMyStmt *s = handle->dir;
  if (!strcmp(op, "reset")) {
    mysql_stmt_free_result(s->stmt);
    mysql_stmt_reset(s->stmt);
    s->started = 0;
    set_null(out);
  } else if (!strcmp(op, "clear")) {
    size_t n = mysql_stmt_param_count(s->stmt);
    memset(s->bound, 0, n);
    set_null(out);
  } else if (!strcmp(op, "bind")) {
    int ok = pdo_my_bind(s, ARG(2), ARG(3), (int)get_long(ARG(4)) & 0xffff);
    if (!ok) pdo_my_invalid_parameter(s->db);
    set_bool(out, ok);
  } else if (!strcmp(op, "step")) {
    if (!s->started && !pdo_my_stmt_start(s)) set_bool(out, 0);
    else pdo_my_fetch(out, s);
  } else if (!strcmp(op, "columns")) {
    unsigned int n = s->metadata ? mysql_num_fields(s->metadata) : 0;
    PArr *cols = new_arr(n);
    const MYSQL_FIELD *fields = s->metadata ? mysql_fetch_fields(s->metadata) : NULL;
    for (unsigned int i = 0; i < n; i++) set_pstr(arr_append(cols), cstr(fields[i].name));
    set_parr(out, cols);
  } else if (!strcmp(op, "column_meta")) {
    pdo_my_column_meta(out, s, get_long(ARG(2)));
  } else if (!strcmp(op, "clear_metadata")) {
    pdo_my_clear_columns(s);
    set_null(out);
  } else if (!strcmp(op, "row_count")) {
    mysqli_count(out, s->ncolumns ? mysql_stmt_num_rows(s->stmt) : mysql_stmt_affected_rows(s->stmt));
  } else if (!strcmp(op, "finalize")) {
    pdo_my_clear_columns(s);
    mysql_stmt_close(s->stmt);
    pdo_my_release_db(s->db);
    free(s->params);
    free(s->integers);
    free(s->bound);
    free(s);
    handle->dir = NULL;
    set_null(out);
  } else fatalf("Error", "PDO: unsupported MySQL statement operation %s", op);
  return 1;
#undef ARG
}
