// The SQLite bytecode machine of nfcast (lib/ast/nfcast_sqlvm.hpp; docs/notes/ast.md, "SQLite bytecode"), checked against SQLite.
//
// Every statement runs twice: with sqlite3_step (SQLite's own interpreter) and on the nfcast machine. The rows (each value with its
// type), the error message, and for statements that write, every table of the database afterwards, must be the same. Then the
// counters: what ran in nfcast, what SQLite ran, the calls of SQL functions written in nfcast, a reprepare after a schema change.
// NFCAST_GC_STRESS=1 runs it with a collection at every safe point.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nfcast.hpp"
#include "nfcast_sqlvm.hpp"
#include "sqlite3.h"

using nfcast::Value;

static int failures = 0, checks = 0;

static void check(bool ok, const std::string& what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

static std::string hex(const void* p, int n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (int k = 0; k < n; ++k) {
    unsigned char c = static_cast<const unsigned char*>(p)[k];
    s += d[c >> 4];
    s += d[c & 15];
  }
  return s;
}

static std::string fmt_real(double r) {
  char b[64];
  std::snprintf(b, sizeof b, "%.17g", r);
  return b;
}

// A value as typed text: "i:5", "r:2.5", "t:abc", "b:00ff", "n".
static std::string typed_sqlite(sqlite3_stmt* st, int c) {
  switch (sqlite3_column_type(st, c)) {
    case SQLITE_INTEGER: return "i:" + std::to_string(sqlite3_column_int64(st, c));
    case SQLITE_FLOAT: return "r:" + fmt_real(sqlite3_column_double(st, c));
    case SQLITE_TEXT: return "t:" + std::string(reinterpret_cast<const char*>(sqlite3_column_text(st, c)), static_cast<std::size_t>(sqlite3_column_bytes(st, c)));
    case SQLITE_BLOB: return "b:" + hex(sqlite3_column_blob(st, c), sqlite3_column_bytes(st, c));
    default: return "n";
  }
}

static std::string typed_nfcast(const Value& v) {
  std::string_view b;
  switch (v.t) {
    case nfcast::T_INT: return "i:" + std::to_string(v.i);
    case nfcast::T_FLT: return "r:" + fmt_real(v.d);
    case nfcast::T_STR: return "t:" + std::string(v.s()->view());
    case nfcast::T_NIL: return "n";
    default:
      if (nfcast::sql_blob_bytes(v, &b)) return "b:" + hex(b.data(), static_cast<int>(b.size()));
      return std::string("?") + nfcast::State::type_name(v);
  }
}

struct Param {
  enum K { Null, Int, Real, Text, Blob } k;
  long long i = 0;
  double r = 0;
  std::string s;
};

static Param P_null() { return Param{Param::Null}; }
static Param P_int(long long i) { Param p{Param::Int}; p.i = i; return p; }
static Param P_real(double r) { Param p{Param::Real}; p.r = r; return p; }
static Param P_text(const std::string& s) { Param p{Param::Text}; p.s = s; return p; }
static Param P_blob(const std::string& s) { Param p{Param::Blob}; p.s = s; return p; }

// Runs SQL with sqlite3_step: the rows, one string per row ("i:1|t:x"), or "error: message".
static std::vector<std::string> by_sqlite(sqlite3* db, const std::string& sql, const std::vector<Param>& ps) {
  std::vector<std::string> out;
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
    out.push_back(std::string("prepare error: ") + sqlite3_errmsg(db));
    return out;
  }
  for (std::size_t k = 0; k < ps.size(); ++k) {
    int i = static_cast<int>(k) + 1;
    const Param& p = ps[k];
    switch (p.k) {
      case Param::Null: sqlite3_bind_null(st, i); break;
      case Param::Int: sqlite3_bind_int64(st, i, p.i); break;
      case Param::Real: sqlite3_bind_double(st, i, p.r); break;
      case Param::Text: sqlite3_bind_text(st, i, p.s.data(), static_cast<int>(p.s.size()), SQLITE_TRANSIENT); break;
      case Param::Blob: sqlite3_bind_blob(st, i, p.s.data(), static_cast<int>(p.s.size()), SQLITE_TRANSIENT); break;
    }
  }
  int rc;
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    std::string row;
    for (int c = 0; c < sqlite3_column_count(st); ++c) row += (c ? "|" : "") + typed_sqlite(st, c);
    out.push_back(row);
  }
  if (rc != SQLITE_DONE) out.push_back(std::string("error: ") + sqlite3_errmsg(db));
  sqlite3_finalize(st);
  return out;
}

static std::vector<Value> to_values(nfcast::State& S, const std::vector<Param>& ps) {
  std::vector<Value> v;
  for (const Param& p : ps) {
    switch (p.k) {
      case Param::Null: v.push_back(Value()); break;
      case Param::Int: v.push_back(Value::integer(p.i)); break;
      case Param::Real: v.push_back(Value::number(p.r)); break;
      case Param::Text: v.push_back(S.strv(p.s)); break;
      case Param::Blob: v.push_back(nfcast::sql_blob(S, p.s)); break;
    }
  }
  return v;
}

// The same on the machine. *REFUSED is set when the machine refused the program (the rows are then empty).
static std::vector<std::string> by_nfcast(nfcast::State& S, sqlite3* db, const std::string& sql, const std::vector<Param>& ps,
                                          std::string* refused, Value* fn_out = nullptr) {
  std::vector<std::string> out;
  std::string err;
  nfcast::Closure* cl = nfcast::sql_load(S, db, sql, &err);
  if (!cl) {
    if (err.rfind("refused: ", 0) == 0) {
      *refused = err;
      return out;
    }
    out.push_back("prepare error: " + err);
    return out;
  }
  Value fn = Value::function(cl);
  int pin = S.pin(fn);
  std::vector<Value> args = to_values(S, ps);
  for (const Value& a : args) S.extra_roots.push_back(a);
  try {
    nfcast::sql_run(S, fn, args.data(), static_cast<int>(args.size()), [&](const Value* cols, int n) {
      std::string row;
      for (int c = 0; c < n; ++c) row += (c ? "|" : "") + typed_nfcast(cols[c]);
      out.push_back(row);
    });
  } catch (const nfcast::Thrown& t) {
    out.push_back("error: " + (t.v.t == nfcast::T_STR ? std::string(t.v.s()->view()) : S.tostring(t.v)));
  }
  S.extra_roots.resize(S.extra_roots.size() - args.size());
  if (fn_out) *fn_out = fn;
  else S.unpin(pin);
  return out;
}

static std::string join(const std::vector<std::string>& v) {
  std::string s;
  for (const std::string& x : v) s += "  " + x + "\n";
  return s.empty() ? "  (no rows)\n" : s;
}

static void exec(sqlite3* db, const char* sql) {
  char* msg = nullptr;
  if (sqlite3_exec(db, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
    std::printf("setup failed: %s\n  %s\n", msg ? msg : "?", sql);
    std::exit(1);
  }
}

static const char* kSchema = R"SQL(
PRAGMA foreign_keys = ON;
CREATE TABLE t(a INTEGER PRIMARY KEY, b INT, c REAL, d TEXT, e BLOB, f);
CREATE INDEX t_b ON t(b);
CREATE INDEX t_dc ON t(d COLLATE NOCASE, c);
CREATE TABLE u(x INT, y TEXT, z REAL, PRIMARY KEY(x, y)) WITHOUT ROWID;
CREATE TABLE big(k INTEGER PRIMARY KEY, v TEXT);
CREATE TABLE w(id INTEGER PRIMARY KEY, grp TEXT, val INT, r REAL);
CREATE VIEW tv AS SELECT a, b * 2 AS b2, upper(d) AS ud FROM t WHERE b IS NOT NULL;
CREATE TABLE g(a INT, b INT GENERATED ALWAYS AS (a * 10) VIRTUAL, c TEXT GENERATED ALWAYS AS ('#' || a) STORED);
CREATE TABLE chk(x INT CHECK (x > 0), y TEXT NOT NULL, z INT UNIQUE);
CREATE TABLE log(msg TEXT);
CREATE TRIGGER chk_ins AFTER INSERT ON chk BEGIN INSERT INTO log VALUES ('ins ' || new.x); END;
CREATE TABLE acct(id INTEGER PRIMARY KEY, owner TEXT, bal INT);
CREATE TABLE xfer(id INTEGER PRIMARY KEY, src INT REFERENCES acct(id) ON DELETE CASCADE, amt INT);
CREATE TABLE audit(n INTEGER PRIMARY KEY, what TEXT, v);
CREATE TRIGGER acct_guard BEFORE UPDATE OF bal ON acct WHEN new.bal < 0 BEGIN SELECT RAISE(ABORT, 'overdrawn'); END;
CREATE TRIGGER acct_upd AFTER UPDATE OF bal ON acct BEGIN
  INSERT INTO audit(what, v) VALUES ('bal ' || old.id, new.bal - old.bal);
END;
CREATE TRIGGER xfer_ins AFTER INSERT ON xfer BEGIN
  UPDATE acct SET bal = bal - new.amt WHERE id = new.src;
  INSERT INTO audit(what, v) VALUES ('xfer', new.amt * 1.5);
END;
CREATE TRIGGER acct_del BEFORE DELETE ON acct BEGIN INSERT INTO audit(what, v) VALUES ('del ' || old.owner, NULL); END;
CREATE VIEW rich AS SELECT id, owner, bal FROM acct WHERE bal >= 100;
CREATE TRIGGER rich_ins INSTEAD OF INSERT ON rich BEGIN INSERT INTO acct(owner, bal) VALUES (upper(new.owner), max(new.bal, 100)); END;
CREATE TABLE cnt(k INTEGER PRIMARY KEY, c INT);
CREATE TRIGGER cnt_chain AFTER INSERT ON cnt WHEN new.k < 5 BEGIN INSERT INTO cnt VALUES (new.k + 1, new.c * 2); END;
)SQL";

static void fill(sqlite3* db) {
  exec(db, kSchema);
  exec(db, R"SQL(
INSERT INTO t VALUES (1, 10, 1.5, 'apple', x'00ff10', 'mixed');
INSERT INTO t VALUES (2, 20, 2.0, 'Banana', NULL, 42);
INSERT INTO t VALUES (3, NULL, -3.25, 'cherry', x'', 4.5);
INSERT INTO t VALUES (4, 40, NULL, NULL, x'deadbeef', NULL);
INSERT INTO t VALUES (5, 10, 1e300, 'apple pie', x'01', x'02');
INSERT INTO t VALUES (6, -7, 0.0, '12', NULL, '7.0');
INSERT INTO t VALUES (7, 9223372036854775807, 2.5, ' 3 ', NULL, -9223372036854775808);
INSERT INTO t VALUES (8, 3, 3, 'APPLE', NULL, 'apple');
INSERT INTO acct(owner, bal) VALUES ('ann', 100), ('bob', 50), ('cy', 0);
INSERT INTO u VALUES (1, 'one', 1.0), (2, 'two', 2.5), (2, 'deux', 2.25), (3, 'three', NULL), (10, 'ten', -1);
INSERT INTO w(grp, val, r) VALUES ('a', 1, 0.5), ('a', 5, 1.5), ('b', 2, NULL), ('b', 7, 2.0), ('c', NULL, 3.0), ('a', 3, -1.0), ('c', 4, 4.0);
INSERT INTO g(a) VALUES (1), (2), (NULL);
)SQL");
  std::string big = "INSERT INTO big VALUES ";
  for (int k = 1; k <= 300; ++k) {
    big += (k > 1 ? "," : "") + std::string("(") + std::to_string(k) + ", '" + std::string(static_cast<std::size_t>(k % 7 == 0 ? 5000 : 20), static_cast<char>('a' + k % 26)) + "')";
  }
  exec(db, big.c_str());
}

struct Case {
  std::string sql;
  std::vector<Param> params;
};

int main() {
  nfcast::State S;
  S.open_libs();
  if (const char* g = std::getenv("NFCAST_GC_STRESS")) S.gc_stress = g[0] == '1';

  sqlite3 *dbA = nullptr, *dbB = nullptr;  // A: sqlite3_step, B: the machine (the same contents)
  sqlite3_open(":memory:", &dbA);
  sqlite3_open(":memory:", &dbB);
  fill(dbA);
  fill(dbB);

  // An SQL function written in nfcast, on both connections (A calls it through SQLite, B through the machine).
  std::string err;
  nfcast::Closure* fchunk = S.load(R"LUA(
    return function(a, b)
      if a == nil then return nil end
      if type(a) == "string" then return a .. "!" end
      if b == "boom" then error("boom from nfcast") end
      return a * 2 + (b or 0)
    end)LUA", "udf", &err);
  check(fchunk != nullptr, "load the SQL function: " + err);
  nfcast::Rets fr;
  S.call(Value::function(fchunk), nullptr, 0, fr);
  Value twice = fr.first();
  check(nfcast::sql_create_function(S, dbA, "twice", -1, twice, &err), "create_function A: " + err);
  check(nfcast::sql_create_function(S, dbB, "twice", -1, twice, &err), "create_function B: " + err);

  std::vector<Case> reads = {
    {"SELECT 1, 2.5, 'x', NULL, x'ab'", {}},
    {"SELECT a, b, c, d, e, f FROM t ORDER BY a", {}},
    {"SELECT a, b + 1, b - a, b * 3, b / 3, b % 3, c / 2, c * c, -b, +d FROM t", {}},
    {"SELECT a, b / 0, b % 0, c / 0, 5 / 2, 5.0 / 2, -5 % 3, 5 % -3, 7.5 % 2", {}},
    {"SELECT 9223372036854775807 + 1, -9223372036854775808 - 1, 9223372036854775807 * 2, -9223372036854775808 / -1, (-9223372036854775807-1) % -1", {}},
    {"SELECT b & 6, b | 1, b << 2, b >> 1, ~b, 1 << 63, 1 << 64, -8 >> 1, -8 >> 70, 3 << -1, b << a FROM t", {}},
    {"SELECT d || '-' || a, a || b, c || '', NULL || 'x', e || 'z', 1e300 || '' FROM t", {}},
    {"SELECT a FROM t WHERE b = 10", {}},
    {"SELECT a FROM t WHERE b > 5 AND c < 3 ORDER BY a DESC", {}},
    {"SELECT a, b < c, b <= c, b = c, b <> c, b >= c, b > c, b IS c, b IS NOT c FROM t", {}},
    {"SELECT a, d < 'b', d = 'apple', d > f, d = f, f = 42, f = '42', f < 5, e = x'01' FROM t", {}},
    {"SELECT a FROM t WHERE d = 'APPLE' COLLATE NOCASE ORDER BY a", {}},
    {"SELECT a FROM t WHERE d BETWEEN 'a' AND 'c' ORDER BY d", {}},
    {"SELECT a, d LIKE 'a%', d GLOB '*e*', d LIKE '%P%' ESCAPE '\\' FROM t", {}},
    {"SELECT a, CASE WHEN b > 15 THEN 'big' WHEN b > 5 THEN 'mid' ELSE 'small' END, iif(c > 1, 'y', 'n'), coalesce(b, c, d), nullif(b, 10), ifnull(d, '?') FROM t", {}},
    {"SELECT a, b IN (10, 20, 30), b NOT IN (10, 40), d IN ('apple', 'cherry'), b IN (SELECT x FROM u) FROM t", {}},
    {"SELECT a, typeof(a), typeof(b), typeof(c), typeof(d), typeof(e), typeof(f) FROM t", {}},
    {"SELECT a, CAST(d AS INTEGER), CAST(d AS REAL), CAST(c AS TEXT), CAST(b AS BLOB), CAST(f AS NUMERIC) FROM t", {}},
    {"SELECT length(d), upper(d), lower(d), substr(d, 2, 3), instr(d, 'p'), replace(d, 'p', 'P'), trim(d), hex(e), quote(f) FROM t", {}},
    {"SELECT abs(b), round(c, 1), max(b, c), min(b, c), sign(c), printf('%5.2f|%d|%s', c, b, d), format('%x', b) FROM t WHERE a < 7", {}},
    {"SELECT abs(-9223372036854775808)", {}},
    {"SELECT count(*), count(b), sum(b), total(c), avg(c), min(d), max(d), group_concat(d, ',') FROM t", {}},
    {"SELECT grp, count(*), sum(val), avg(r), min(val), max(r) FROM w GROUP BY grp ORDER BY grp", {}},
    {"SELECT grp, sum(val) AS s FROM w GROUP BY grp HAVING s > 5 ORDER BY s DESC", {}},
    {"SELECT DISTINCT b FROM t ORDER BY b", {}},
    {"SELECT DISTINCT grp, val > 2 FROM w ORDER BY 1, 2", {}},
    {"SELECT a, d FROM t ORDER BY d COLLATE NOCASE, a LIMIT 3 OFFSET 2", {}},
    {"SELECT a FROM t ORDER BY c DESC NULLS LAST, a", {}},
    {"SELECT t.a, u.y FROM t JOIN u ON u.x = t.a ORDER BY 1, 2", {}},
    {"SELECT t.a, u.y, u.z FROM t LEFT JOIN u ON u.x = t.a ORDER BY 1, 2", {}},
    {"SELECT x, y FROM u WHERE x = 2 ORDER BY y", {}},
    {"SELECT x, y, z FROM u WHERE x > 1 AND y < 'tz' ORDER BY x DESC, y", {}},
    {"SELECT a FROM t WHERE a = 3", {}},
    {"SELECT a FROM t WHERE a > 2 AND a <= 6", {}},
    {"SELECT a FROM t WHERE a IN (1, 5, 99)", {}},
    {"SELECT a, (SELECT count(*) FROM w WHERE w.val > t.b) FROM t ORDER BY a", {}},
    {"SELECT a FROM t WHERE EXISTS (SELECT 1 FROM u WHERE u.x = t.a)", {}},
    {"SELECT b FROM t UNION SELECT x FROM u ORDER BY 1", {}},
    {"SELECT b FROM t UNION ALL SELECT x FROM u", {}},
    {"SELECT b FROM t INTERSECT SELECT x FROM u", {}},
    {"SELECT b FROM t EXCEPT SELECT x FROM u ORDER BY 1", {}},
    {"WITH c(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM c WHERE n < 50) SELECT sum(n), count(*), max(n) FROM c", {}},
    {"WITH RECURSIVE fib(i, a, b) AS (SELECT 1, 0, 1 UNION ALL SELECT i + 1, b, a + b FROM fib WHERE i < 90) SELECT i, a FROM fib WHERE i % 10 = 0", {}},
    {"WITH x AS MATERIALIZED (SELECT b * 2 AS v FROM t) SELECT v FROM x WHERE v > 10 ORDER BY v", {}},
    {"SELECT grp, val, sum(val) OVER (PARTITION BY grp ORDER BY id), row_number() OVER (ORDER BY val), rank() OVER (ORDER BY grp) FROM w ORDER BY id", {}},
    {"SELECT id, lag(val) OVER (ORDER BY id), lead(r, 2) OVER (ORDER BY id), avg(val) OVER (ORDER BY id ROWS BETWEEN 1 PRECEDING AND 1 FOLLOWING) FROM w", {}},
    {"SELECT json_object('a', a, 'd', d), json_array(b, c, json('[1,2]')), json_extract('{\"x\":[1,2,3]}', '$.x[1]') FROM t WHERE a < 4", {}},
    {"SELECT json_group_array(d), json_group_object(a, b) FROM t", {}},
    {"SELECT key, value FROM json_each('{\"a\":1,\"b\":[2,3],\"c\":null}')", {}},
    {"SELECT value FROM generate_series(1, 10, 3)", {}},
    {"SELECT a, b2, ud FROM tv ORDER BY a", {}},
    {"SELECT a, b, c FROM g ORDER BY rowid", {}},
    {"SELECT k, length(v), substr(v, 4990) FROM big WHERE k % 7 = 0 ORDER BY k DESC LIMIT 5", {}},
    {"SELECT count(*), sum(length(v)), max(k) FROM big", {}},
    {"SELECT k FROM big WHERE v LIKE 'c%' ORDER BY k", {}},
    {"SELECT ?1, ?2, ?3, ?4, ?5, typeof(?1), typeof(?5)", {P_int(7), P_real(2.5), P_text("hi"), P_null(), P_blob(std::string("\0\1", 2))}},
    {"SELECT a FROM t WHERE b > ? AND d LIKE ? ORDER BY a", {P_int(5), P_text("%p%")}},
    {"SELECT a FROM t WHERE a = ?", {P_text("3")}},
    {"SELECT a FROM t WHERE a = ?", {P_real(4.0)}},
    {"SELECT a FROM t WHERE b = ?", {P_text("20")}},
    {"SELECT ? + 1, ? || 'x', ? * 2", {P_text("41"), P_int(5), P_text("abc")}},
    {"SELECT twice(b), twice(d), twice(c, 1), twice(NULL) FROM t ORDER BY a", {}},
    {"SELECT sum(twice(val)) FROM w", {}},
    {"SELECT twice(1, 'boom')", {}},
    {"SELECT a FROM t WHERE twice(b) > 30 ORDER BY a", {}},
    {"SELECT zeroblob(4), length(zeroblob(1000)), hex(zeroblob(3)), length(randomblob(5))", {}},
    {"SELECT unicode('é'), char(65, 66), 'a' || char(0) || 'b', length('a' || char(0) || 'b')", {}},
    {"SELECT 1 WHERE 0", {}},
    {"SELECT count(*) FROM t WHERE 0", {}},
    {"SELECT max(a) FROM t", {}},
    {"SELECT min(d), max(c) FROM t WHERE b IS NOT NULL", {}},
    {"SELECT a, d FROM t WHERE d > 'a' COLLATE NOCASE AND d < 'b' COLLATE NOCASE ORDER BY d COLLATE NOCASE, c", {}},
    {"SELECT likelihood(b > 1, 0.9), unlikely(a), x'00' < x'0000', '' < x'', 1 < '', NULL IS NULL, 1 IS TRUE, 0 IS NOT FALSE FROM t LIMIT 2", {}},
    {"SELECT a, b, c FROM t WHERE (b, c) > (10, 1.5) ORDER BY a", {}},
    {"SELECT a FROM t ORDER BY random() IS NULL, a LIMIT 3", {}},
    {"SELECT total_changes() >= 0, sqlite_version() = sqlite_version()", {}},
    {"SELECT a FROM t WHERE rowid IN (SELECT a FROM t WHERE b > 10) ORDER BY 1", {}},
    {"SELECT (SELECT y FROM u ORDER BY x LIMIT 1), (SELECT max(z) FROM u)", {}},
    {"SELECT x, sum(z) FILTER (WHERE z > 0) FROM u GROUP BY x", {}},
    {"SELECT group_concat(DISTINCT grp) FROM w", {}},
    {"SELECT count(DISTINCT val), sum(DISTINCT val) FROM w", {}},
    {"SELECT 1.0 * 9007199254740993, 9007199254740993 = 9007199254740993.0, 2 = 2.0, '2' = 2, 3 > 2.5", {}},
    {"SELECT a FROM t WHERE c = 2", {}},
    {"SELECT a FROM t WHERE c = 2 AND b = 20.0", {}},
    {"SELECT a, c FROM t WHERE c > 1 ORDER BY c", {}},
  };

  int refused = 0;
  for (const Case& c : reads) {
    std::vector<std::string> a = by_sqlite(dbA, c.sql, c.params);
    std::string why;
    std::vector<std::string> b = by_nfcast(S, dbB, c.sql, c.params, &why);
    if (!why.empty()) {
      ++refused;
      std::printf("refused: %s  (%s)\n", c.sql.c_str(), why.c_str());
      continue;
    }
    check(a == b, c.sql + "\nsqlite3_step:\n" + join(a) + "nfcast:\n" + join(b));
  }

  // Statements that write: run on both connections, then every table must be the same.
  std::vector<Case> writes = {
    {"INSERT INTO t(b, c, d) VALUES (100, 1.25, 'new')", {}},
    {"INSERT INTO t(b, c, d, e) VALUES (?, ?, ?, ?)", {P_int(5), P_real(-0.5), P_text("param"), P_blob("xyz")}},
    {"INSERT INTO t(b, d) SELECT x * 100, y FROM u WHERE x > 1", {}},
    {"UPDATE t SET c = c * 2, d = upper(d) WHERE b < 50", {}},
    {"UPDATE t SET f = twice(b) WHERE b IS NOT NULL", {}},
    {"DELETE FROM t WHERE b IS NULL", {}},
    {"INSERT INTO u VALUES (2, 'two', 9) ON CONFLICT(x, y) DO UPDATE SET z = excluded.z + 1", {}},
    {"INSERT INTO u VALUES (4, 'four', 4) RETURNING x, y, z", {}},
    {"UPDATE w SET val = val + 100 WHERE grp = 'a' RETURNING id, val", {}},
    {"DELETE FROM w WHERE val IS NULL RETURNING *", {}},
    {"INSERT INTO chk VALUES (0, 'y', 1)", {}},
    {"INSERT INTO chk VALUES (1, NULL, 1)", {}},
    {"INSERT INTO chk VALUES (2, 'a', 1)", {}},
    {"INSERT INTO chk VALUES (3, 'b', 1)", {}},
    {"INSERT INTO g(a) VALUES (7)", {}},
    {"REPLACE INTO big VALUES (3, 'replaced')", {}},
    {"DELETE FROM big WHERE k > 250", {}},
    {"INSERT INTO w(grp, val) VALUES ('z', 1), ('z', 2), ('z', 3)", {}},
    // triggers and foreign key actions: sub-programs (OP_Program)
    {"INSERT INTO chk VALUES (9, 'z', 9)", {}},
    {"INSERT INTO xfer(src, amt) VALUES (1, 30), (2, 20)", {}},
    {"INSERT INTO xfer(src, amt) VALUES (?, ?)", {P_int(2), P_int(40)}},
    {"UPDATE acct SET bal = bal + 5 WHERE owner <> 'cy' RETURNING id, bal", {}},
    {"UPDATE acct SET bal = bal - 1000 WHERE id = 1", {}},
    {"INSERT INTO rich(owner, bal) VALUES ('dee', 7), ('eve', 500)", {}},
    {"DELETE FROM acct WHERE id = 2", {}},
    {"INSERT INTO cnt VALUES (1, 3)", {}},
    {"PRAGMA recursive_triggers = 1", {}},
    {"INSERT INTO cnt VALUES (0, 1)", {}},
  };
  for (const Case& c : writes) {
    std::vector<std::string> a = by_sqlite(dbA, c.sql, c.params);
    std::string why;
    std::vector<std::string> b = by_nfcast(S, dbB, c.sql, c.params, &why);
    if (!why.empty()) {
      ++refused;
      std::printf("refused: %s  (%s)\n", c.sql.c_str(), why.c_str());
      b = by_sqlite(dbB, c.sql, c.params);  // keep the two databases the same
    }
    check(a == b, c.sql + "\nsqlite3_step:\n" + join(a) + "nfcast:\n" + join(b));
    for (const char* tab : {"t", "u", "w", "big", "g", "chk", "log", "acct", "xfer", "audit", "cnt"}) {
      std::string q = std::string("SELECT * FROM ") + tab + " ORDER BY 1, 2";
      std::vector<std::string> ta = by_sqlite(dbA, q, {}), tb = by_sqlite(dbB, q, {});
      check(ta == tb, "after: " + c.sql + "\ntable " + tab + " differs:\nsqlite3_step:\n" + join(ta) + "nfcast:\n" + join(tb));
    }
  }

  // The machine at work: a scan with arithmetic and a comparison runs mostly in nfcast.
  {
    Value fn;
    std::string why;
    std::vector<std::string> r = by_nfcast(S, dbB, "SELECT sum(k * 2 + 1) FROM big WHERE k % 3 = 1", {}, &why, &fn);
    check(why.empty() && r.size() == 1, "scan runs on the machine");
    nfcast::SqlStats st = nfcast::sql_stats(fn);
    check(st.native > 0 && st.generic > 0 && st.rows == 1, "native and generic instructions are counted");
    // Per row: Rowid (SQLite), Remainder and Ne (nfcast); per matching row also Rowid, Multiply, Add (nfcast) and AggStep (SQLite).
    check(st.native >= 2 * 250 + 2 * 83 && st.bailouts == 0,
          "the arithmetic and the comparison of each row run in nfcast (native " + std::to_string(st.native) + ", bailouts " +
              std::to_string(st.bailouts) + ")");
    std::string listing = nfcast::sql_listing(fn);
    check(listing.find("nfcast") != std::string::npos && listing.find("sqlite") != std::string::npos, "listing marks both kinds");
  }
  {
    Value fn;
    std::string why;
    by_nfcast(S, dbB, "SELECT twice(k) FROM big WHERE k < 11", {}, &why, &fn);
    nfcast::SqlStats st = nfcast::sql_stats(fn);
    check(st.script_calls == 10, "the SQL function written in nfcast is called directly by the machine (" + std::to_string(st.script_calls) + ")");
  }
  // A schema change between two runs: the second run reprepares, as sqlite3_step does.
  {
    std::string why;
    nfcast::Closure* cl = nfcast::sql_load(S, dbB, "SELECT * FROM u WHERE x = 1", &err);
    check(cl != nullptr, "load for the schema change: " + err);
    Value fn = Value::function(cl);
    int pin = S.pin(fn);
    std::vector<std::string> rows;
    auto collect = [&](const Value* cols, int n) {
      std::string row;
      for (int c = 0; c < n; ++c) row += (c ? "|" : "") + typed_nfcast(cols[c]);
      rows.push_back(row);
    };
    nfcast::sql_run(S, fn, nullptr, 0, collect);
    exec(dbB, "ALTER TABLE u ADD COLUMN extra TEXT DEFAULT 'dflt'");
    exec(dbA, "ALTER TABLE u ADD COLUMN extra TEXT DEFAULT 'dflt'");
    nfcast::sql_run(S, fn, nullptr, 0, collect);
    check(rows.size() == 2 && rows[0] == "i:1|t:one|r:1" && rows[1] == "i:1|t:one|r:1|t:dflt",
          "the statement sees the new column after the schema change: " + (rows.size() == 2 ? rows[0] + " / " + rows[1] : std::string("?")));
    check(nfcast::sql_stats(fn).reprepares == 1, "one reprepare");
    S.unpin(pin);
  }
  // A trigger's sub-program runs with SQLite's code: its instructions are counted apart, nothing is refused.
  {
    std::string err;
    nfcast::Closure* cl = nfcast::sql_load(S, dbB, "INSERT INTO xfer(src, amt) VALUES (3, 0)", &err);
    check(cl != nullptr, "a trigger statement loads: " + err);
    if (cl) {
      Value fn = Value::function(cl);
      int pin = S.pin(fn);
      nfcast::sql_run(S, fn, nullptr, 0, [](const Value*, int) {});
      by_sqlite(dbA, "INSERT INTO xfer(src, amt) VALUES (3, 0)", {});
      nfcast::SqlStats st = nfcast::sql_stats(fn);
      check(st.sub_steps > 10 && st.native > 0, "sub-program steps counted: " + std::to_string(st.sub_steps));
      S.unpin(pin);
    }
    check(refused == 0, "no statement of the lists was refused");
  }
  // Refused programs: EXPLAIN; errors of prepare.
  {
    std::string e1;
    check(nfcast::sql_load(S, dbB, "EXPLAIN SELECT 1", &e1) == nullptr && e1 == "refused: an EXPLAIN statement", "EXPLAIN is refused: " + e1);
    std::string e3;
    check(nfcast::sql_load(S, dbB, "SELECT 1; SELECT 2", &e3) == nullptr && e3 == "more than one SQL statement", "two statements: " + e3);
    std::string e4;
    check(nfcast::sql_load(S, dbB, "SELECT nosuch()", &e4) == nullptr && e4 == "no such function: nosuch", "prepare error: " + e4);
  }
  // A script error in an SQL function leaves the statement reset: the next run works.
  {
    std::string why;
    std::vector<std::string> a = by_nfcast(S, dbB, "SELECT twice(k, 'boom') FROM big", {}, &why);
    check(a.size() == 1 && a[0].find("boom from nfcast") != std::string::npos, "the function's error ends the statement: " + join(a));
    std::vector<std::string> b = by_nfcast(S, dbB, "SELECT count(*) FROM big", {}, &why);
    check(b.size() == 1 && b[0] == "i:250", "the connection is usable after the error: " + join(b));
  }

  sqlite3_close_v2(dbA);
  sqlite3_close_v2(dbB);
  S.collect();
  std::printf("%d checks, %d failures, %d refused\n", checks, failures, refused);
  return failures ? 1 : 0;
}
