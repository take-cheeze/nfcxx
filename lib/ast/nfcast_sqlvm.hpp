// nfcast: SQLite bytecode run by the nfcast machine (docs/notes/ast.md, "SQLite bytecode").
//
// An SQL statement is prepared by SQLite as usual; its program (the VDBE bytecode that EXPLAIN lists) becomes the body of an nfcast
// function. Calling the function runs the program: its registers are nfcast values on the nfcast stack, the common instructions
// (moves, constants, arithmetic, comparisons, jumps, subroutines, results, calls of SQL functions written in nfcast) run in nfcast,
// and every other instruction (cursors, b-trees, records, sorting, aggregates, built-in functions, transactions) runs as SQLite's own
// code for that one instruction (lib/ast/nfcast_sqlvm_shim.c). The registers an instruction of SQLite's reads are written back to
// SQLite's register array before it runs, and the ones it writes are read again after, so both sides always see the same values.
//
// The machine is lib/ast/nfcast_sqlvm.cpp; it needs lib/ast/nfcast_sqlvm_shim.c, which is SQLite itself (scripts/setup-sqlvm.sh).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "nfcast.hpp"

struct sqlite3;

namespace nfcast {

// Prepares SQL (one statement) on DB and returns a function that runs it on the nfcast machine. Called with N arguments, the
// function binds them to the statement's parameters ?1 .. ?N (nil is NULL, a boolean 0 or 1, an integer, a float, a string TEXT, a
// value made by sql_blob a BLOB), runs the statement to its end and returns an array of rows; a row is an array of its columns
// (NULL is nil) with the field n, the number of columns. An SQL error is a script error whose value is SQLite's message.
// Null with *ERR set when SQLite cannot prepare the SQL, or when the machine refuses the program: "refused: ..." (an EXPLAIN
// statement, a database not in UTF-8). A trigger or foreign key action (OP_Program) runs its sub-program with SQLite's code. DB must stay open
// while the function lives (close it with sqlite3_close_v2, or after the State).
Closure* sql_load(State& S, sqlite3* db, std::string_view sql, std::string* err);

// Runs FN, a function made by sql_load, with the parameters ARGS[0 .. N), calling ROW with the columns of each result row instead
// of building a table. The values are valid during the call (strings and blobs are collectable objects the stack holds).
void sql_run(State& S, const Value& fn, const Value* args, int n, const std::function<void(const Value* cols, int ncols)>& row);

// Was FN made by sql_load.
bool sql_is_statement(const Value& fn);

// What a statement's runs did (summed over its runs).
struct SqlStats {
  std::uint64_t runs = 0;
  std::uint64_t native = 0;      // instructions run by nfcast
  std::uint64_t generic = 0;     // instructions run by SQLite's code (including a native instruction whose operands nfcast left to it)
  std::uint64_t bailouts = 0;    // native instructions that went to SQLite's code (operands of another kind: text, a blob, an overflow)
  std::uint64_t flushes = 0;     // registers written back to SQLite's register array before an instruction of SQLite's
  std::uint64_t loads = 0;       // registers read from SQLite's register array after an instruction of SQLite's changed them
  std::uint64_t rows = 0;        // result rows
  std::uint64_t script_calls = 0;  // calls of SQL functions written in nfcast, made by the machine without SQLite's function call
  std::uint64_t sub_steps = 0;   // instructions of sub-programs (triggers, foreign key actions), all run by SQLite's code
  std::uint64_t reprepares = 0;  // runs restarted on a new program after the schema changed (SQLITE_SCHEMA)
};
SqlStats sql_stats(const Value& fn);
// The program of FN as the machine sees it, one instruction per line: "  12 Column  p1 p2 p3  [nfcast|sqlite]".
std::string sql_listing(const Value& fn);

// A BLOB value (a host object holding the bytes); and the bytes of one (false when V is not a blob).
Value sql_blob(State& S, std::string_view bytes);
bool sql_blob_bytes(const Value& v, std::string_view* out);

// Registers FN (a script or native function of S) as the SQL function NAME with NARGS arguments (-1: any number) on DB. SQLite calls it
// when it runs a statement itself (sqlite3_step); a statement run by the machine calls it directly, with the registers as arguments.
// Its result must be nil, a boolean, a number, a string or a blob; an error it raises is the error of the statement. The function
// stays pinned until DB closes (which must happen before S is destroyed). False with *ERR set when SQLite refuses the definition.
bool sql_create_function(State& S, sqlite3* db, const char* name, int nargs, const Value& fn, std::string* err);

// The script library `sql`:
//   sql.open(path)            a database (":memory:" for one in memory); its methods:
//     db:exec(sql)            runs SQL (any number of statements) with sqlite3_exec; returns nothing
//     db:prepare(sql)         sql_load: a function; raises "refused: ..." for a program the machine does not run
//     db:rows(sql, ...)       runs SQL once with the parameters and returns its rows, on the machine, or with sqlite3_step when the
//                             machine refuses the program
//     db:func(name, n, f)     sql_create_function
//     db:close()              sqlite3_close_v2
//   sql.blob(s)               a BLOB with the bytes of the string s; blob.len, blob.bytes (a string), tostring(blob) "blob: N bytes"
//   sql.stats(f)              a table of the SqlStats of a statement function
//   sql.listing(f)            sql_listing
void open_sql(State& S);

}  // namespace nfcast
