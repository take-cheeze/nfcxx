// nfcpoly: SQL statements run by nfcast's SQLite bytecode machine, for every language of a Context. See nfcpoly_sql.hpp.
#include "nfcpoly_sql.hpp"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "nfcast.hpp"
#include "nfcast_sqlvm.hpp"
#include "sqlite3.h"

namespace nfcpoly {
namespace {

using detail::Var;

// A database and the nfcast engine that runs its statements. Shared by the SqlDb object and every SqlStatement made from it, so
// the engine outlives the statements.
struct Core {
  std::unique_ptr<nfcast::State> S;
  sqlite3* db = nullptr;
  std::vector<std::unique_ptr<Value>> funcs;  // the script functions registered with func (referenced by their natives)

  explicit Core(const std::string& path) : S(new nfcast::State()) {
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
      std::string msg = db ? sqlite3_errmsg(db) : "out of memory";
      sqlite3_close(db);
      db = nullptr;
      throw std::runtime_error("cannot open " + path + ": " + msg);
    }
  }
  ~Core() {
    // The statements of this database are unreachable now (each SqlStatement holds the Core): collect them, which finalizes their
    // sqlite3_stmt, so that the close is a real one and runs the destructors of the SQL functions (which unpin from S) while S lives.
    S->collect();
    close();
    S.reset();
  }
  void close() {
    if (!db) return;
    sqlite3_close_v2(db);
    db = nullptr;
  }
  sqlite3* open_db() const {
    if (!db) throw std::runtime_error("the database is closed");
    return db;
  }
};

// A column of a row, or the result of an SQL function, as a language-neutral value.
Var to_var(const nfcast::Value& v) {
  switch (v.t) {
    case nfcast::T_INT: return Var::integer(static_cast<long long>(v.i));
    case nfcast::T_FLT: return Var::real(v.d);
    case nfcast::T_TRUE: return Var::integer(1);
    case nfcast::T_STR: return Var::string(std::string(v.s()->view()));
    default: break;
  }
  std::string_view bytes;
  if (nfcast::sql_blob_bytes(v, &bytes)) return Var::string(std::string(bytes));
  return Var();  // NULL (and the NULL that OP_Null with P1 makes)
}

// A parameter, or an argument of an SQL function call made by SQL, for the engine. False when V has no SQL value.
bool to_engine(nfcast::State& S, const Var& v, nfcast::Value* out) {
  switch (v.kind()) {
    case Var::Nil: *out = nfcast::Value(); return true;
    case Var::Bool: *out = nfcast::Value::integer(v.b() ? 1 : 0); return true;
    case Var::Int: *out = nfcast::Value::integer(v.i()); return true;
    case Var::Float: *out = nfcast::Value::number(v.d()); return true;
    case Var::Str: *out = S.strv(v.s()); return true;
    default: return false;
  }
}

std::string error_text(nfcast::State& S, const nfcast::Thrown& t) {
  return t.v.t == nfcast::T_STR ? std::string(t.v.s()->view()) : S.tostring(t.v);
}

// The parameters of a run: nil, or an array of values.
std::vector<Var> params_of(const Value& params) {
  if (params.is_nil()) return {};
  if (!params.is_array()) throw std::runtime_error("the parameters must be an array, not " + params.class_name());
  std::vector<Var> out;
  for (const Value& p : params.as<std::vector<Value>>()) out.push_back(p.var());
  return out;
}

// Runs FN (made by nfcast::sql_load) with PS and returns its rows.
Value run_statement(Core& c, const nfcast::Value& fn, const std::vector<Var>& ps) {
  nfcast::State& S = *c.S;
  c.open_db();
  std::vector<nfcast::Value> args(ps.size());
  for (std::size_t k = 0; k < ps.size(); ++k)
    if (!to_engine(S, ps[k], &args[k]))
      throw std::runtime_error("bad parameter #" + std::to_string(k + 1) + " (" + detail::type_name_of(ps[k]) + ")");
  std::size_t roots = S.extra_roots.size();
  S.extra_roots.insert(S.extra_roots.end(), args.begin(), args.end());
  std::vector<Var> rows;
  try {
    nfcast::sql_run(S, fn, args.data(), static_cast<int>(args.size()), [&](const nfcast::Value* cols, int n) {
      std::vector<Var> row;
      row.reserve(static_cast<std::size_t>(n));
      for (int k = 0; k < n; ++k) row.push_back(to_var(cols[k]));
      rows.push_back(Var::array(std::move(row)));
    });
  } catch (const nfcast::Thrown& t) {
    S.extra_roots.resize(roots);
    throw std::runtime_error(error_text(S, t));
  }
  S.extra_roots.resize(roots);
  return Value(Var::array(std::move(rows)));
}

// A statement the machine refuses (an EXPLAIN): sqlite3_step.
Value rows_by_sqlite(sqlite3* db, const std::string& sql, const std::vector<Var>& ps) {
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
  std::unique_ptr<sqlite3_stmt, int (*)(sqlite3_stmt*)> guard(st, &sqlite3_finalize);
  for (std::size_t k = 0; k < ps.size(); ++k) {
    int i = static_cast<int>(k) + 1;
    const Var& v = ps[k];
    switch (v.kind()) {
      case Var::Nil: sqlite3_bind_null(st, i); break;
      case Var::Bool: sqlite3_bind_int(st, i, v.b() ? 1 : 0); break;
      case Var::Int: sqlite3_bind_int64(st, i, v.i()); break;
      case Var::Float: sqlite3_bind_double(st, i, v.d()); break;
      case Var::Str: sqlite3_bind_text(st, i, v.s().data(), static_cast<int>(v.s().size()), SQLITE_TRANSIENT); break;
      default: throw std::runtime_error("bad parameter #" + std::to_string(i) + " (" + detail::type_name_of(v) + ")");
    }
  }
  std::vector<Var> rows;
  int rc;
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    std::vector<Var> row;
    for (int k = 0; k < sqlite3_column_count(st); ++k) {
      switch (sqlite3_column_type(st, k)) {
        case SQLITE_INTEGER: row.push_back(Var::integer(sqlite3_column_int64(st, k))); break;
        case SQLITE_FLOAT: row.push_back(Var::real(sqlite3_column_double(st, k))); break;
        case SQLITE_NULL: row.push_back(Var()); break;
        default: {
          const char* p = static_cast<const char*>(sqlite3_column_blob(st, k));
          row.push_back(Var::string(std::string(p ? p : "", static_cast<std::size_t>(sqlite3_column_bytes(st, k)))));
        }
      }
    }
    rows.push_back(Var::array(std::move(row)));
  }
  if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
  return Value(Var::array(std::move(rows)));
}

// A statement prepared once; its function stays pinned in the engine while this lives.
struct Prepared {
  std::shared_ptr<Core> core;
  int pin;
  nfcast::Value fn;
  Prepared(std::shared_ptr<Core> c, nfcast::Value f) : core(std::move(c)), pin(core->S->pin(f)), fn(f) {}
  ~Prepared() { core->S->unpin(pin); }
};

// An SQL function written in a script language: the engine's native function that calls it.
void call_script(nfcast::State& S, nfcast::Args a, nfcast::Rets& r, nfcast::Native& self) {
  const Value* fn = static_cast<const Value*>(self.data);
  std::vector<Var> argv;
  argv.reserve(static_cast<std::size_t>(a.n));
  for (int k = 0; k < a.n; ++k) argv.push_back(to_var(a.v[k]));
  Var res;
  try {
    res = detail::call_in(fn->var(), std::string(), argv);
  } catch (const std::exception& e) {
    S.error(S.strv(e.what()));  // the error of the statement
  }
  nfcast::Value v;
  if (!to_engine(S, res, &v)) S.error(S.strv("bad result of an SQL function (" + detail::type_name_of(res) + ")"));
  r.push(v);
}

}  // namespace

struct SqlStatement {
  std::shared_ptr<Prepared> p;
  Value run(const Value& params) { return run_statement(*p->core, p->fn, params_of(params)); }
  std::string listing() const { return nfcast::sql_listing(p->fn); }
  nfcast::SqlStats stats() const { return nfcast::sql_stats(p->fn); }
};

struct SqlDb {
  std::shared_ptr<Core> c;
  explicit SqlDb(const std::string& path) : c(std::make_shared<Core>(path)) {}

  void exec(const std::string& sql) {
    char* msg = nullptr;
    if (sqlite3_exec(c->open_db(), sql.c_str(), nullptr, nullptr, &msg) != SQLITE_OK) {
      std::string m = msg ? msg : sqlite3_errmsg(c->db);
      sqlite3_free(msg);
      throw std::runtime_error(m);
    }
  }
  // Null when the machine refuses the program (*REFUSED set); throws for an SQL error.
  nfcast::Closure* load(const std::string& sql, bool* refused) {
    std::string err;
    nfcast::Closure* cl = nfcast::sql_load(*c->S, c->open_db(), sql, &err);
    *refused = false;
    if (!cl) {
      if (err.rfind("refused: ", 0) != 0) throw std::runtime_error(err);
      *refused = true;
    }
    return cl;
  }
  Value rows(const std::string& sql, const Value& params) {
    bool refused;
    nfcast::Closure* cl = load(sql, &refused);
    if (refused) return rows_by_sqlite(c->db, sql, params_of(params));
    Prepared p(c, nfcast::Value::function(cl));
    return run_statement(*c, p.fn, params_of(params));
  }
  SqlStatement prepare(const std::string& sql) {
    bool refused;
    nfcast::Closure* cl = load(sql, &refused);
    if (refused) throw std::runtime_error("refused: " + sql);
    return SqlStatement{std::make_shared<Prepared>(c, nfcast::Value::function(cl))};
  }
  void func(const std::string& name, int nargs, const Value& fn) {
    nfcast::State& S = *c->S;
    c->funcs.push_back(std::unique_ptr<Value>(new Value(fn)));
    nfcast::Native* nat = S.new_native(&call_script, "sql function", c->funcs.back().get());
    std::string err;
    if (!nfcast::sql_create_function(S, c->open_db(), name.c_str(), nargs, nfcast::Value::function(nat), &err))
      throw std::runtime_error(err);
  }
  void close() { c->close(); }
};

void bind_sql(Context& ctx) {
  ctx.def_class<SqlStatement>("SqlStatement")
      .method_fn("run", [](SqlStatement& s, Value params) { return s.run(params); }, 0)
      .method("listing", &SqlStatement::listing)
      .property_fn("runs", [](const SqlStatement& s) { return static_cast<long long>(s.stats().runs); })
      .property_fn("native", [](const SqlStatement& s) { return static_cast<long long>(s.stats().native); })
      .property_fn("generic", [](const SqlStatement& s) { return static_cast<long long>(s.stats().generic); })
      .property_fn("sub_steps", [](const SqlStatement& s) { return static_cast<long long>(s.stats().sub_steps); })
      .property_fn("script_calls", [](const SqlStatement& s) { return static_cast<long long>(s.stats().script_calls); });
  ctx.def_class<SqlDb>("SqlDb")
      .ctor<std::string>()
      .method("exec", &SqlDb::exec)
      .method_fn("rows", [](SqlDb& d, const std::string& sql, Value params) { return d.rows(sql, params); }, 1)
      .method("prepare", &SqlDb::prepare)
      .method_fn("func", [](SqlDb& d, const std::string& name, int nargs, Value fn) { d.func(name, nargs, fn); })
      .method("close", &SqlDb::close);
}

}  // namespace nfcpoly
