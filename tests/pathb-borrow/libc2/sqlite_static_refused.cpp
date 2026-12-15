// EXIT: 3
// DIAG: refused: transient call argument must be the constant SQLITE_TRANSIENT
// SQLITE_STATIC (a null destructor) leaves the statement holding the caller's pointer, which a noescape contract
// cannot state.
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
int run(sqlite3_stmt *st, const std::string &k) {
  return sqlite3_bind_text(st, 1, k.data(), static_cast<int>(k.size()), SQLITE_STATIC);
}
