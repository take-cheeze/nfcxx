// Timings of nfcast's SQLite bytecode machine against sqlite3_step (docs/notes/ast.md, "SQLite bytecode"). Not a test: it prints the
// time of each query both ways (the best of 5 runs) and checks only that the two give the same rows.
//   ./nfcxx -O2 -I lib/ast -I build/sqlvm/src tests/ast/sqlvm/bench.cpp lib/ast/nfcast_*.cpp tools/lua54bc/lua54_chunk.cpp \
//       build/sqlvm/<backend>/nfcast_sqlvm_shim.o -o bench -lpthread -ldl -lm
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "nfcast.hpp"
#include "nfcast_sqlvm.hpp"
#include "sqlite3.h"

using nfcast::Value;
using Clock = std::chrono::steady_clock;

static double now_ms() { return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count(); }

static std::string cell_sqlite(sqlite3_stmt* st, int c) {
  const unsigned char* t = sqlite3_column_text(st, c);
  return t ? reinterpret_cast<const char*>(t) : "NULL";
}

static std::string cell_nfcast(nfcast::State& S, const Value& v) {
  if (v.is_nil()) return "NULL";
  if (v.t == nfcast::T_FLT) {  // as SQLite prints a REAL
    char b[64];
    sqlite3_snprintf(sizeof b, b, "%!.15g", v.d);
    return b;
  }
  return S.tostring(v);
}

int main(int argc, char** argv) {
  int nrows = argc > 1 ? std::atoi(argv[1]) : 200000;
  nfcast::State S;
  S.open_libs();
  sqlite3* db = nullptr;
  sqlite3_open(":memory:", &db);
  std::string fill = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INT, b REAL, s TEXT);"
                     "WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM c WHERE n < " + std::to_string(nrows) + ")"
                     " INSERT INTO t SELECT n, (n * 7919) % 1000, n * 0.5, 'k' || (n % 97) FROM c;"
                     "CREATE INDEX t_a ON t(a);";
  sqlite3_exec(db, fill.c_str(), nullptr, nullptr, nullptr);
  std::string err;
  nfcast::Closure* f = S.load("return function(x) return x * 3 + 1 end", "bench", &err);
  nfcast::Rets fr;
  S.call(Value::function(f), nullptr, 0, fr);
  nfcast::sql_create_function(S, db, "triple1", 1, fr.first(), &err);

  const char* queries[] = {
    "SELECT count(*) FROM t WHERE a % 3 = 1 AND b > 10",
    "SELECT sum(a * 2 + id), max(b - a) FROM t WHERE a < 500",
    "SELECT a, count(*), sum(b) FROM t GROUP BY a ORDER BY a LIMIT 5",
    "SELECT count(*) FROM t WHERE s = 'k42'",
    "WITH RECURSIVE c(i, x) AS (SELECT 0, 0 UNION ALL SELECT i + 1, (x * 31 + i) % 1000003 FROM c WHERE i < 300000) SELECT max(x) FROM c",
    "SELECT sum(triple1(a)) FROM t",
    "SELECT id FROM t WHERE a = 77 ORDER BY id LIMIT 3",
  };
  std::printf("%-100s %10s %10s %7s\n", "query", "sqlite ms", "nfcast ms", "native");
  for (const char* q : queries) {
    std::vector<std::string> ra, rb;
    double ta = 1e30, tb = 1e30;
    for (int rep = 0; rep < 5; ++rep) {
      ra.clear();
      sqlite3_stmt* st = nullptr;
      sqlite3_prepare_v2(db, q, -1, &st, nullptr);
      double t0 = now_ms();
      while (sqlite3_step(st) == SQLITE_ROW)
        for (int c = 0; c < sqlite3_column_count(st); ++c) ra.push_back(cell_sqlite(st, c));
      double t1 = now_ms();
      sqlite3_finalize(st);
      if (t1 - t0 < ta) ta = t1 - t0;
    }
    nfcast::Closure* cl = nfcast::sql_load(S, db, q, &err);
    if (!cl) {
      std::printf("%-100s refused: %s\n", q, err.c_str());
      continue;
    }
    Value fn = Value::function(cl);
    int pin = S.pin(fn);
    for (int rep = 0; rep < 5; ++rep) {
      rb.clear();
      double t0 = now_ms();
      nfcast::sql_run(S, fn, nullptr, 0, [&](const Value* cols, int n) {
        for (int c = 0; c < n; ++c) rb.push_back(cell_nfcast(S, cols[c]));
      });
      double t1 = now_ms();
      if (t1 - t0 < tb) tb = t1 - t0;
    }
    nfcast::SqlStats st = nfcast::sql_stats(fn);
    double share = st.native + st.generic ? 100.0 * static_cast<double>(st.native) / static_cast<double>(st.native + st.generic) : 0;
    std::printf("%-100.100s %10.2f %10.2f %6.0f%%%s\n", q, ta, tb, share, ra == rb ? "" : "  ROWS DIFFER");
    S.unpin(pin);
  }
  sqlite3_close_v2(db);
  return 0;
}
