// EXIT: 1
// DIAG: use-after-scope: sql
// The tail pointer sqlite3_prepare_v2 writes points into the SQL text, so it dies with that buffer.
struct sqlite3;
struct sqlite3_stmt;
extern "C" {
int sqlite3_open_v2(const char *, sqlite3 **, int, const char *);
int sqlite3_close(sqlite3 *);
int sqlite3_prepare_v2(sqlite3 *, const char *, int, sqlite3_stmt **, const char **);
int sqlite3_bind_text(sqlite3_stmt *, int, const char *, int, void (*)(void *));
int sqlite3_bind_int64(sqlite3_stmt *, int, long long);
int sqlite3_step(sqlite3_stmt *);
int sqlite3_reset(sqlite3_stmt *);
int sqlite3_finalize(sqlite3_stmt *);
int sqlite3_column_bytes(sqlite3_stmt *, int);
const void *sqlite3_column_blob(sqlite3_stmt *, int);
const char *sqlite3_errmsg(sqlite3 *);
}
#define SQLITE_TRANSIENT ((void (*)(void *)) - 1)
#define SQLITE_STATIC ((void (*)(void *))0)
int run(sqlite3 *db) {
  sqlite3_stmt *st = nullptr;
  const char *tail = nullptr;
  {
    char sql[16] = "SELECT 1";
    sqlite3_prepare_v2(db, sql, -1, &st, &tail);
  }
  return tail[0];
}
