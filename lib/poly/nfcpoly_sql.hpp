// nfcpoly: SQL statements run by nfcast's SQLite bytecode machine (lib/ast/nfcast_sqlvm.hpp), for every language of a Context
// (docs/notes/poly.md, "SQL"). Link nfcpoly_sql.cpp, the lib/ast/nfcast_*.cpp files (nfcast_sqlvm.cpp included) and the shim
// object that scripts/setup-sqlvm.sh builds (build/sqlvm/<backend>/nfcast_sqlvm_shim.o, which is SQLite itself).
//
//   nfcpoly::Context ctx;
//   nfcpoly::bind_sql(ctx);
//   ctx.eval_void("ruby", "db = SqlDb.new(':memory:'); db.exec('CREATE TABLE t(x)')");
//   ctx.eval_void("python", "db = SqlDb(':memory:')");     // every language sees the same classes
//
// SqlDb.new(path)                 a database (":memory:" for one in memory), with its own nfcast engine that runs its statements
//   db.exec(sql)                  runs SQL (any number of statements) with sqlite3_exec
//   db.rows(sql [, params])       runs one statement on the machine and returns its rows: an array of arrays of the columns.
//                                 PARAMS is an array bound to ?1 .. ?N. A statement the machine refuses (EXPLAIN) runs with
//                                 sqlite3_step instead
//   db.prepare(sql)               a SqlStatement: the statement prepared once, run many times
//   db.func(name, nargs, fn)      FN, a function of the script (any language of the context), is the SQL function NAME with NARGS
//                                 arguments (-1: any number). The machine calls it directly; so does sqlite3_step
//   db.close()                    closes the database; its statements fail afterwards
// SqlStatement
//   st.run([params])              the rows, as db.rows
//   st.listing()                  the program, one instruction a line, each marked nfcast or sqlite
//   st.runs, st.native, st.generic, st.sub_steps, st.script_calls   what its runs did (nfcast::SqlStats)
//
// Values: NULL is nil (None, null, nil), INTEGER an integer, REAL a float, TEXT a string, and a BLOB a string of its bytes. A
// parameter is nil, a boolean (1 or 0), an integer, a float or a string (TEXT). An SQL error, or an error of an SQL function, is an
// error of the script that called rows or run (a C++ std::runtime_error with SQLite's message).
#pragma once
#include "nfcpoly.hpp"

namespace nfcpoly {

void bind_sql(Context& ctx);

}  // namespace nfcpoly
