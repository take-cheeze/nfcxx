// EXIT: 0
// The SQLite handles are external memory: open and prepare write them, and a string bound with SQLITE_TRANSIENT is
// copied by the library (scripts/pathb-sqlite.effects).
#include <string>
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
int run(const char *path, const std::string &k) {
  sqlite3 *db = nullptr;
  if (sqlite3_open_v2(path, &db, 2, nullptr) != 0) { sqlite3_close(db); return 1; }
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT 1 WHERE a = ?1", -1, &st, nullptr) != 0) {
    const char *m = sqlite3_errmsg(db);
    int r = m[0];
    sqlite3_close(db);
    return r;
  }
  sqlite3_bind_text(st, 1, k.data(), static_cast<int>(k.size()), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 2, 5);
  int rc = sqlite3_step(st);
  const void *b = sqlite3_column_blob(st, 0);
  int n = sqlite3_column_bytes(st, 0);
  sqlite3_reset(st);
  sqlite3_finalize(st);
  sqlite3_close(db);
  return rc + n + (b != nullptr);
}
