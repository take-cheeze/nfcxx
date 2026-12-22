// nfcast: SQLite bytecode run by the nfcast machine (nfcast_sqlvm.hpp; docs/notes/ast.md, "SQLite bytecode").
//
// A statement's program becomes the body of an nfcast function (SqlBody). A run keeps the registers as nfcast values in a block of
// the nfcast stack (so the collector sees them) and steps through the program. An instruction whose kind the shim marks as one of
// nfcast's (NFCSQ_K_*) runs here when its operands are of the kinds handled here; every other instruction, and those whose operands
// are not, runs as SQLite's own code for that instruction (nfcsq_step1) on SQLite's register array (aMem).
//
// The two register arrays are kept in step lazily, register by register: R_DIRTY means the nfcast value is newer (an instruction run
// here wrote it), R_STALE that SQLite's is (an instruction of SQLite's wrote it, or the run just started). Before SQLite runs an
// instruction, the dirty registers it reads (the shim lists them; -1 is all) are written to aMem; after, the registers it writes are
// marked stale, and are read from aMem when an instruction run here next needs them. A value that has no nfcast form (an aggregate's
// accumulator, a value with a subtype or a pointer, a RowSet, ...) stays in aMem: an instruction that would read it here goes to
// SQLite's code instead.
#include "nfcast_sqlvm.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#include "nfcast_impl.hpp"
#include "sqlite3.h"
#include "nfcast_sqlvm_shim.h"

namespace nfcast {

namespace {

// ---- blobs -------------------------------------------------------------------------------------------------------------------
const char kBlobKey = 0;

struct SqlBlob : HostObject {
  std::string bytes;
  explicit SqlBlob(std::string_view b) : bytes(b) {}
  const void* type_key() const override { return &kBlobKey; }
  HostMember* member(State& S, String* name) override;
  std::string describe() const override { return "blob: " + std::to_string(bytes.size()) + " bytes"; }
  bool same_as(const HostObject* other) const override {
    return other->type_key() == &kBlobKey && static_cast<const SqlBlob*>(other)->bytes == bytes;
  }
};

struct BlobLen : HostMember {
  Value get(State&, HostObject* self) override { return Value::integer(static_cast<std::int64_t>(static_cast<SqlBlob*>(self)->bytes.size())); }
  void set(State& S, HostObject*, const Value&) override { S.rt_error("blob.len is read-only"); }
  void call(State& S, HostObject*, Args, Rets&) override { S.rt_error("blob.len is not a method"); }
};
struct BlobBytes : HostMember {
  Value get(State& S, HostObject* self) override {
    const std::string& b = static_cast<SqlBlob*>(self)->bytes;
    count_bytes(b.size(), b.size());
    return S.strv(b);
  }
  void set(State& S, HostObject*, const Value&) override { S.rt_error("blob.bytes is read-only"); }
  void call(State& S, HostObject*, Args, Rets&) override { S.rt_error("blob.bytes is not a method"); }
};
BlobLen blob_len;
BlobBytes blob_bytes;

HostMember* SqlBlob::member(State&, String* name) {
  std::string_view n = name->view();
  if (n == "len") return &blob_len;
  if (n == "bytes") return &blob_bytes;
  return nullptr;
}

bool is_blob(const Value& v) { return v.t == T_HOST && v.hostobj()->type_key() == &kBlobKey; }

// ---- values ------------------------------------------------------------------------------------------------------------------
// The nfcast form of a register's value. NULL is nil; the NULL of OP_Null with P1 (MEM_Cleared, which differs from another NULL
// only for OP_Eq and OP_Ne with SQLITE_NULLEQ) is false, which no other SQL value is.
Value to_value(State& S, const nfcsq_val& v) {
  switch (v.type) {
    case NFCSQ_INT: return Value::integer(v.i);
    case NFCSQ_REAL: return Value::number(v.r);
    case NFCSQ_TEXT: return S.strv(std::string_view(v.z, static_cast<std::size_t>(v.n)));
    case NFCSQ_BLOB: return sql_blob(S, std::string_view(v.z, static_cast<std::size_t>(v.n)));
    case NFCSQ_CLEARED: return Value::boolean(false);
    default: return Value();
  }
}

// The SQL form of an nfcast value; false when it has none (a table, a function, true: a register never holds those).
bool to_sql(const Value& v, nfcsq_val* o) {
  o->i = 0;
  o->r = 0;
  o->z = nullptr;
  o->n = 0;
  switch (v.t) {
    case T_NIL: o->type = NFCSQ_NULL; return true;
    case T_FALSE: o->type = NFCSQ_CLEARED; return true;
    case T_INT: o->type = NFCSQ_INT; o->i = v.i; return true;
    case T_FLT: o->type = NFCSQ_REAL; o->r = v.d; return true;
    case T_STR: o->type = NFCSQ_TEXT; o->z = v.s()->data(); o->n = static_cast<int>(v.s()->len); return true;
    case T_HOST:
      if (!is_blob(v)) return false;
      o->type = NFCSQ_BLOB;
      o->z = static_cast<SqlBlob*>(v.hostobj())->bytes.data();
      o->n = static_cast<int>(static_cast<SqlBlob*>(v.hostobj())->bytes.size());
      return true;
    default: return false;
  }
}

inline bool is_null(const Value& v) { return v.t == T_NIL || v.t == T_FALSE; }

// A value from a script (a parameter, a function's result) as a register value: false is 0, true is 1 (never the cleared NULL).
// False when it is not one (a table, a function, a host object that is not a blob).
bool script_to_register(const Value& v, Value* out) {
  if (v.t == T_FALSE || v.t == T_TRUE) {
    *out = Value::integer(v.t == T_TRUE ? 1 : 0);
    return true;
  }
  if (v.t == T_FLT && std::isnan(v.d)) {  // SQLite never holds a NaN: it is NULL (sqlite3VdbeMemSetDouble)
    *out = Value();
    return true;
  }
  if (v.t == T_NIL || v.t == T_INT || v.t == T_FLT || v.t == T_STR || is_blob(v)) {
    *out = v;
    return true;
  }
  return false;
}

// ---- SQL functions written in nfcast --------------------------------------------------------------------------------------------
struct SqlFunc {
  State* S;
  int pin;
};

void sql_func_destroy(void* p) {
  SqlFunc* f = static_cast<SqlFunc*>(p);
  f->S->unpin(f->pin);
  delete f;
}

// SQLite's call of the function (sqlite3_step, or an instruction of SQLite's in the machine).
void sql_trampoline(sqlite3_context* ctx, int argc, sqlite3_value** argv) {
  SqlFunc* fd = static_cast<SqlFunc*>(sqlite3_user_data(ctx));
  State& S = *fd->S;
  std::vector<Value> args(static_cast<std::size_t>(argc));
  std::size_t rooted = S.extra_roots.size();
  for (int k = 0; k < argc; ++k) {
    nfcsq_val v;
    nfcsq_value(argv[k], &v);
    args[static_cast<std::size_t>(k)] = to_value(S, v);
    S.extra_roots.push_back(args[static_cast<std::size_t>(k)]);
  }
  Rets out;
  try {
    S.call(S.pinned(fd->pin), args.data(), argc, out);
  } catch (const Thrown& t) {
    S.extra_roots.resize(rooted);
    std::string msg = t.v.t == T_STR ? std::string(t.v.s()->view()) : S.tostring(t.v);
    sqlite3_result_error(ctx, msg.c_str(), static_cast<int>(msg.size()));
    return;
  }
  S.extra_roots.resize(rooted);
  Value r;
  if (!script_to_register(out.first(), &r)) {
    std::string msg = std::string("bad result of an SQL function (") + State::type_name(out.first()) + ")";
    sqlite3_result_error(ctx, msg.c_str(), static_cast<int>(msg.size()));
    return;
  }
  nfcsq_val v;
  to_sql(r, &v);
  switch (v.type) {
    case NFCSQ_INT: sqlite3_result_int64(ctx, v.i); break;
    case NFCSQ_REAL: sqlite3_result_double(ctx, v.r); break;
    case NFCSQ_TEXT: sqlite3_result_text(ctx, v.z, v.n, SQLITE_TRANSIENT); break;
    case NFCSQ_BLOB: sqlite3_result_blob(ctx, v.z, v.n, SQLITE_TRANSIENT); break;
    default: sqlite3_result_null(ctx); break;
  }
}

#ifdef NFCAST_COUNT_NODES
// ---- the counts of a count build (docs/notes/ast.md, "Counts per line") ----
// The "line" of an instruction is its address as EXPLAIN lists it plus one (0 is callgrind's unknown), the function its opcode and
// the statement's text, the file "sql".
enum : std::uint8_t { D_NONE, D_COLUMN, D_RECORD_READ, D_ROWID, D_INSERT, D_RECORD_WRITE };
std::uint8_t data_of(const nfcsq_op& o) {
  std::string_view n = o.name ? o.name : "";
  // OPFLAG_TYPEOFARG (0x80; with OPFLAG_LENGTHARG, octet_length): only the type or the byte count is wanted, not the content
  if (n == "Column") return (o.p5 & 0x80) ? D_NONE : D_COLUMN;
  if (n == "RowData" || n == "SorterData") return D_RECORD_READ;
  if (n == "Rowid" || n == "IdxRowid") return D_ROWID;
  if (n == "Insert") return D_INSERT;
  if (n == "IdxInsert" || n == "SorterInsert") return D_RECORD_WRITE;
  return D_NONE;
}
// SQL on one line, at most 80 bytes of it, then a hash of all of it so that two statements are not one.
std::string count_label(const char* sql) {
  std::string s;
  for (const char* p = sql ? sql : ""; *p; ++p) {
    if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
      if (!s.empty() && s.back() != ' ') s += ' ';
    } else {
      s += *p;
    }
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == ';')) s.pop_back();
  if (s.size() > 80) {
    std::uint32_t h = 2166136261u;
    for (char c : s) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    char tail[16];
    std::snprintf(tail, sizeof tail, "~%08x", static_cast<unsigned>(h));
    s = s.substr(0, 80) + tail;
  }
  return s;
}
#endif

enum : std::uint8_t { R_STALE = 1, R_DIRTY = 2, R_LISTED = 4 /* compact() only */ };
const int kSqlBodyKind = 0x5351;  // Node::node_kind of a SqlBody

}  // namespace

// ---- the body ----------------------------------------------------------------------------------------------------------------
struct SqlBody : Node {
  sqlite3* db = nullptr;
  sqlite3_stmt* st = nullptr;
  nfcsq_op* ops = nullptr;
  int nop = 0, nmem = 0, nvar = 0;
  std::vector<Value> kval;  // the constants of OP_String8 / OP_String (their strings are in the Proto's consts) and OP_Real
  bool running = false;
  SqlStats stats;
  const std::function<void(const Value*, int)>* sink = nullptr;  // sql_run: rows go here instead of into a table
#ifdef NFCAST_COUNT_NODES
  std::vector<LineCount*> counts;  // per instruction, the counter of its line (filled as they run)
  std::vector<std::uint8_t> data;  // per instruction, what record data it moves (data_of)
  std::string label;
#endif

  ~SqlBody() override {
    nfcsq_prog_free(ops);
    sqlite3_finalize(st);
  }
  Value eval(Frame&) override { return Value(); }  // never: a body runs as a statement, from call_closure
  int exec(Frame& f) override;
  int node_kind() const override { return kSqlBodyKind; }

  // Reads the statement's program (again, after a reprepare). Null on success, else what was refused.
  const char* snapshot(State& S, Proto* P) {
    nfcsq_prog_free(ops);
    ops = nullptr;
    const char* refuse = nullptr;
    if (nfcsq_prog(st, &ops, &nop, &nmem, &nvar, &refuse) != SQLITE_OK) return refuse ? refuse : "the program";
    kval.assign(static_cast<std::size_t>(nop), Value());
#ifdef NFCAST_COUNT_NODES
    counts.assign(static_cast<std::size_t>(nop), nullptr);  // the program changed: the opcodes at these addresses may have
    data.resize(static_cast<std::size_t>(nop));
    for (int pc = 0; pc < nop; ++pc) data[static_cast<std::size_t>(pc)] = data_of(ops[pc]);
    label = count_label(sqlite3_sql(st));
#endif
    for (int pc = 0; pc < nop; ++pc) {
      const nfcsq_op& o = ops[pc];
      if (o.kind == NFCSQ_K_STRING) {
        String* s = S.str(std::string_view(o.z, static_cast<std::size_t>(o.zn)));
        P->consts.push_back(s);
        kval[static_cast<std::size_t>(pc)] = Value::str(s);
      } else if (o.kind == NFCSQ_K_REAL) {
        double d;
        std::memcpy(&d, &o.i64, sizeof d);
        kval[static_cast<std::size_t>(pc)] = Value::number(d);
      }
    }
    return nullptr;
  }
};

namespace {

// One run of a statement.
struct Machine {
  State& S;
  SqlBody& b;
  sqlite3_stmt* st;
  Value* R = nullptr;  // the registers 0 .. nmem, on the nfcast stack
  std::vector<std::uint8_t> rs;
  // The registers that may be dirty, for the instructions that read every register: a register is listed once each time it becomes
  // dirty (an entry whose register is no longer dirty is skipped). Compacted when full.
  std::vector<int> dirty;
  std::size_t ndirty = 0;
  nfcsq_carry carry{};
  bool started = false;  // nfcsq_begin succeeded and nfcsq_end has not been called
  int cur = 0;           // the instruction SQLite's code is running (while nfcsq_step1 runs)
  std::uint64_t rows = 0;

  Machine(State& s, SqlBody& body) : S(s), b(body), st(body.st) {}

#ifdef NFCAST_COUNT_NODES
  unsigned long long frames_seen = 0;  // carry.frame_steps already counted
  // One instruction of the program dispatched: counted at its line, which also gets the bytes of what it calls.
  void count_dispatch(int pc) {
    LineCount*& c = b.counts[static_cast<std::size_t>(pc)];
    if (!c) {
      const char* name = b.ops[pc].name;
      c = line_count_slot("sql", std::string(name ? name : "?") + " " + b.label, pc + 1);
    }
    ++c->n;
    count_at = c;
  }
  // The instructions of sub-programs (triggers, foreign key actions) run since the last call: the OP_Program's.
  void count_frames(int pc) {
    LineCount* c = b.counts[static_cast<std::size_t>(pc)];
    if (c) c->n += carry.frame_steps - frames_seen;
    frames_seen = carry.frame_steps;
  }
  // After SQLite ran the instruction at PC: the column or record data it read or wrote.
  void count_data(int pc) {
    LineCount* c = b.counts[static_cast<std::size_t>(pc)];
    const nfcsq_op& o = b.ops[pc];
    if (!c) return;
    auto size = [this](int reg) { return static_cast<std::uint64_t>(nfcsq_size(st, reg)); };
    switch (b.data[static_cast<std::size_t>(pc)]) {
      case D_COLUMN: c->lb += size(o.p3); break;
      case D_RECORD_READ: case D_ROWID: c->lb += size(o.p2); break;
      case D_INSERT: c->sb += size(o.p2) + size(o.p3); break;  // the record and the rowid
      case D_RECORD_WRITE: c->sb += size(o.p2); break;
      default: break;
    }
  }
#else
  void count_dispatch(int) {}
  void count_frames(int) {}
  void count_data(int) {}
#endif
  ~Machine() {
    // Left by an exception (a script error in a function, a conversion error): abort the statement as SQLite aborts one.
    if (started) {
      nfcsq_fail(st, SQLITE_ABORT, "abort: a script error left the statement");
      nfcsq_end(st, SQLITE_ERROR);
    }
  }

  // Makes R[r] current; false when aMem[r] has no nfcast form (then SQLite must run the instruction).
  bool load(int r) {
    std::uint8_t& s = rs[static_cast<std::size_t>(r)];
    if (!(s & R_STALE)) return true;
    nfcsq_val v;
    nfcsq_get(st, r, &v);
    if (v.type == NFCSQ_EXOTIC) return false;
    R[r] = to_value(S, v);
    s = 0;
    ++b.stats.loads;
    return true;
  }
  void put(int r, const Value& v) {
    std::uint8_t& s = rs[static_cast<std::size_t>(r)];
    R[r] = v;
    if (!(s & R_DIRTY)) {
      if (ndirty == dirty.size()) compact();
      dirty[ndirty++] = r;
    }
    s = R_DIRTY;
  }
  void flush(int r) {
    nfcsq_val v;
    to_sql(R[r], &v);
    nfcsq_set(st, r, &v);
    rs[static_cast<std::size_t>(r)] = 0;
    ++b.stats.flushes;
  }
  // Keeps the entries of dirty registers only (the list has room for every register: it cannot be full after this).
  void compact() {
    std::size_t keep = 0;
    for (std::size_t k = 0; k < ndirty; ++k) {
      int r = dirty[k];
      std::uint8_t& s = rs[static_cast<std::size_t>(r)];
      if ((s & R_DIRTY) && !(s & R_LISTED)) {
        s |= R_LISTED;
        dirty[keep++] = r;
      }
    }
    for (std::size_t k = 0; k < keep; ++k) rs[static_cast<std::size_t>(dirty[k])] &= static_cast<std::uint8_t>(~R_LISTED);
    ndirty = keep;
  }
  // Before SQLite runs O: the registers it reads that are newer here. An instruction reads a few registers, so their flags are looked
  // at; the list of dirty registers is for one that reads every register.
  void flush_for(const nfcsq_op& o) {
    if (ndirty == 0) return;
    if (o.nr < 0) {
      for (std::size_t k = 0; k < ndirty; ++k) {
        int r = dirty[k];
        if (rs[static_cast<std::size_t>(r)] & R_DIRTY) flush(r);  // not: written by SQLite since, or listed twice and flushed
      }
      ndirty = 0;
      return;
    }
    for (int k = 0; k < o.nr; ++k) {
      int hi = o.r_hi[k] < b.nmem ? o.r_hi[k] : b.nmem;
      for (int r = o.r_lo[k] < 0 ? 0 : o.r_lo[k]; r <= hi; ++r)
        if (rs[static_cast<std::size_t>(r)] & R_DIRTY) flush(r);
    }
  }
  // After SQLite ran O: the registers it wrote are newer there.
  void stale_after(const nfcsq_op& o) {
    if (o.nw < 0) {
      std::fill(rs.begin(), rs.end(), R_STALE);
      ndirty = 0;
      return;
    }
    for (int k = 0; k < o.nw; ++k)
      for (int r = o.w_lo[k]; r <= o.w_hi[k] && r <= b.nmem; ++r) rs[static_cast<std::size_t>(r)] = R_STALE;
  }

  // SQLite's code finished the instruction CUR and is about to run the one at PC: whether it may (the instruction is SQLite's too,
  // and its registers are written back now) or must return to the machine. A run of SQLite's instructions is one call of its
  // interpreter, which saves the work of entering and leaving it at each one. Called from C: throws nothing.
  static int cont(void* ctx, int pc) {
    Machine& m = *static_cast<Machine*>(ctx);
    m.count_frames(m.cur);
    m.stale_after(m.b.ops[m.cur]);
    if (pc < 0 || pc >= m.b.nop) return 0;
    const nfcsq_op& o = m.b.ops[pc];
    if (o.kind != NFCSQ_K_GENERIC) return 0;
    m.count_data(m.cur);  // here when it goes on; when this returns 0, after nfcsq_step1 returns
    m.flush_for(o);
    m.cur = pc;
    m.count_dispatch(pc);
    ++m.b.stats.generic;
    return 1;
  }

  // An SQL error: ends the run and raises the message as a script error.
  [[noreturn]] void sql_error(const std::string& msg) {
    started = false;
    nfcsq_end(st, SQLITE_ERROR);
    S.error(S.strv(msg));
  }
  [[noreturn]] void fail(int rc, const std::string& msg) {
    nfcsq_fail(st, rc, msg.c_str());
    sql_error(msg);
  }

  // A result row.
  void row(Frame& f, const nfcsq_op& o, Table* out) {
    int n = o.p2;
    Value* cols = S.top;
    if (cols + n + 64 > S.stack_end) S.rt_error("stack overflow");
    S.top += n;
    for (int k = 0; k < n; ++k) {
      int r = o.p1 + k;
      if (load(r)) {
        cols[k] = R[r].t == T_FALSE ? Value() : R[r];
      } else {
        nfcsq_val v;
        nfcsq_get_result(st, r, &v);
        cols[k] = to_value(S, v);
      }
    }
#ifdef NFCAST_COUNT_NODES
    for (int k = 0; k < n; ++k) {  // the values the statement hands out
      std::string_view blob;
      std::uint64_t size = cols[k].is_number() ? 8 : 0;
      if (cols[k].t == T_STR) size = cols[k].s()->len;
      else if (sql_blob_bytes(cols[k], &blob)) size = blob.size();
      count_bytes(0, size);
    }
#endif
    ++rows;
    ++b.stats.rows;
    if (b.sink) {
      (*b.sink)(cols, n);
    } else {
      Table* t = S.new_table(static_cast<std::uint32_t>(n), 1);
      for (int k = 0; k < n; ++k)
        if (!cols[k].is_nil()) t->set_int(S, k + 1, cols[k]);
      t->set_str(S, S.str("n"), Value::integer(n));
      out->set_int(S, static_cast<std::int64_t>(rows), Value::table(t));
    }
    S.top = cols;
    (void)f;
  }

  // Runs the program once. Returns false when the schema changed before any row (SQLITE_SCHEMA): the caller reprepares and runs again.
  bool run(Frame& f, Table* out);
};

// SQLite's numeric comparisons: two integers, two floats (never NaN in a register).
template <class T>
inline int cmp3(T a, T b) { return a < b ? -1 : (a > b ? 1 : 0); }

// sqlite3VdbeBooleanValue for the kinds handled here: -1 when the value must go to SQLite (text, a blob).
inline int truth(const Value& v, int if_null) {
  if (v.t == T_INT) return v.i != 0;
  if (v.t == T_FLT) return v.d != 0.0;
  if (is_null(v)) return if_null;
  return -1;
}

bool Machine::run(Frame& f, Table* out) {
  int rc = nfcsq_begin(st);
  if (rc == SQLITE_SCHEMA) return false;
  if (rc == SQLITE_MISUSE) S.error(S.strv("the statement is already running"));
  if (rc != SQLITE_OK) S.error(S.strv(sqlite3_errstr(rc)));
  started = true;
  // The registers: a block of the nfcast stack above the frame, all stale (SQLite's are undefined at the start).
  std::size_t nreg = static_cast<std::size_t>(b.nmem) + 1;
  R = S.top;
  if (R + nreg + 256 > S.stack_end) S.rt_error("stack overflow");
  for (std::size_t k = 0; k < nreg; ++k) R[k] = Value();
  S.top = R + nreg;
  rs.assign(nreg, R_STALE);
  dirty.assign(2 * nreg, 0);
  ndirty = 0;
  carry = nfcsq_carry{};
  carry.cont = &Machine::cont;
  carry.ctx = this;
  const nfcsq_op* ops = b.ops;
  const int nop = b.nop;
  const Value* params = f.va;
  const int nparams = f.nva;
  unsigned ticks = 0;
  int pc = 0;
  for (;;) {
    if (++ticks >= 4096) {
      ticks = 0;
      if (nfcsq_interrupted(st)) fail(SQLITE_INTERRUPT, "interrupted");  // as SQLite's message for SQLITE_INTERRUPT
      safepoint(S);
    }
    if (pc >= nop) {  // past the end: an implicit Halt 0 0
      rc = nfcsq_halt0(st);
      if (rc == SQLITE_DONE) break;
      sql_error(nfcsq_errmsg(st));
    }
    const nfcsq_op& o = ops[pc];
    int next = pc + 1;
    count_dispatch(pc);
    switch (o.kind) {
      case NFCSQ_K_GOTO: next = o.p2; break;
      case NFCSQ_K_GOSUB: put(o.p1, Value::integer(pc)); next = o.p2; break;
      case NFCSQ_K_RETURN:
        if (!load(o.p1)) goto generic;
        if (R[o.p1].t == T_INT) next = static_cast<int>(R[o.p1].i) + 1;
        break;
      case NFCSQ_K_INITCO:
        put(o.p1, Value::integer(o.p3 - 1));
        if (o.p2) next = o.p2;
        break;
      case NFCSQ_K_YIELD: {
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        int dest = static_cast<int>(R[o.p1].i);
        put(o.p1, Value::integer(pc));
        next = dest + 1;
        break;
      }
      case NFCSQ_K_ENDCO: {
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        int caller = static_cast<int>(R[o.p1].i);
        put(o.p1, Value::integer(pc - 1));
        next = ops[caller].p2;
        break;
      }
      case NFCSQ_K_INTEGER: put(o.p2, Value::integer(o.p1)); break;
      case NFCSQ_K_INT64: put(o.p2, Value::integer(o.i64)); break;
      case NFCSQ_K_REAL: case NFCSQ_K_STRING: put(o.p2, b.kval[static_cast<std::size_t>(pc)]); break;
      case NFCSQ_K_NULL: {
        Value v = o.p1 ? Value::boolean(false) : Value();
        int hi = o.p3 > o.p2 ? o.p3 : o.p2;
        for (int r = o.p2; r <= hi; ++r) put(r, v);
        break;
      }
      case NFCSQ_K_VARIABLE: put(o.p2, o.p1 >= 1 && o.p1 <= nparams ? params[o.p1 - 1] : Value()); break;
      case NFCSQ_K_MOVE:
        for (int k = 0; k < o.p3; ++k)
          if (!load(o.p1 + k)) goto generic;
        for (int k = 0; k < o.p3; ++k) {
          put(o.p2 + k, R[o.p1 + k]);
          put(o.p1 + k, Value());
        }
        break;
      case NFCSQ_K_COPY:
        for (int k = 0; k <= o.p3; ++k)
          if (!load(o.p1 + k)) goto generic;
        for (int k = 0; k <= o.p3; ++k) put(o.p2 + k, R[o.p1 + k]);
        break;
      case NFCSQ_K_SCOPY:
        if (!load(o.p1)) goto generic;
        put(o.p2, R[o.p1]);
        break;
      case NFCSQ_K_INTCOPY:
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        put(o.p2, R[o.p1]);
        break;
      case NFCSQ_K_RESULTROW:
        row(f, o, out);
        safepoint(S);
        break;
      case NFCSQ_K_CONCAT: {  // r[P3] = r[P2] || r[P1]
        if (!load(o.p1) || !load(o.p2)) goto generic;
        const Value &a = R[o.p1], &c = R[o.p2];
        if (is_null(a) || is_null(c)) {
          put(o.p3, Value());
        } else if (a.t == T_STR && c.t == T_STR) {
          std::string s;
          s.reserve(a.s()->len + c.s()->len);
          s.append(c.s()->view());
          s.append(a.s()->view());
          put(o.p3, S.strv(s));
        } else {
          goto generic;
        }
        break;
      }
      case NFCSQ_K_ADD: case NFCSQ_K_SUB: case NFCSQ_K_MUL: case NFCSQ_K_DIV: case NFCSQ_K_REM: {  // r[P3] = r[P2] op r[P1]
        if (!load(o.p1) || !load(o.p2)) goto generic;
        const Value &A = R[o.p1], &B = R[o.p2];
        if (A.t == T_INT && B.t == T_INT) {
          std::int64_t iA = A.i, iB = B.i, res = 0;
          switch (o.kind) {
            case NFCSQ_K_ADD: if (__builtin_add_overflow(iB, iA, &res)) goto generic; break;
            case NFCSQ_K_SUB: if (__builtin_sub_overflow(iB, iA, &res)) goto generic; break;
            case NFCSQ_K_MUL: if (__builtin_mul_overflow(iB, iA, &res)) goto generic; break;
            case NFCSQ_K_DIV:
              if (iA == 0) { put(o.p3, Value()); goto done; }
              if (iA == -1 && iB == std::numeric_limits<std::int64_t>::min()) goto generic;
              res = iB / iA;
              break;
            default:
              if (iA == 0) { put(o.p3, Value()); goto done; }
              if (iA == -1) iA = 1;
              res = iB % iA;
              break;
          }
          put(o.p3, Value::integer(res));
        } else if (is_null(A) || is_null(B)) {
          put(o.p3, Value());
        } else if (A.is_number() && B.is_number() && o.kind != NFCSQ_K_REM) {
          double rA = A.t == T_INT ? static_cast<double>(A.i) : A.d;
          double rB = B.t == T_INT ? static_cast<double>(B.i) : B.d;
          switch (o.kind) {
            case NFCSQ_K_ADD: rB += rA; break;
            case NFCSQ_K_SUB: rB -= rA; break;
            case NFCSQ_K_MUL: rB *= rA; break;
            default:
              if (rA == 0.0) { put(o.p3, Value()); goto done; }
              rB /= rA;
              break;
          }
          put(o.p3, std::isnan(rB) ? Value() : Value::number(rB));
        } else {
          goto generic;
        }
        break;
      }
      case NFCSQ_K_BITAND: case NFCSQ_K_BITOR: case NFCSQ_K_SHL: case NFCSQ_K_SHR: {
        if (!load(o.p1) || !load(o.p2)) goto generic;
        const Value &V1 = R[o.p1], &V2 = R[o.p2];
        if (is_null(V1) || is_null(V2)) { put(o.p3, Value()); break; }
        if (V1.t != T_INT || V2.t != T_INT) goto generic;
        std::int64_t iA = V2.i, iB = V1.i;
        int kind = o.kind;
        if (kind == NFCSQ_K_BITAND) {
          iA &= iB;
        } else if (kind == NFCSQ_K_BITOR) {
          iA |= iB;
        } else if (iB != 0) {
          if (iB < 0) {  // a shift by a negative amount goes the other way
            kind = kind == NFCSQ_K_SHL ? NFCSQ_K_SHR : NFCSQ_K_SHL;
            iB = iB > -64 ? -iB : 64;
          }
          if (iB >= 64) {
            iA = (iA >= 0 || kind == NFCSQ_K_SHL) ? 0 : -1;
          } else {
            std::uint64_t uA;
            std::memcpy(&uA, &iA, sizeof uA);
            if (kind == NFCSQ_K_SHL) {
              uA <<= iB;
            } else {
              uA >>= iB;
              if (iA < 0) uA |= (~std::uint64_t{0}) << (64 - iB);
            }
            std::memcpy(&iA, &uA, sizeof iA);
          }
        }
        put(o.p3, Value::integer(iA));
        break;
      }
      case NFCSQ_K_BITNOT:
        if (!load(o.p1)) goto generic;
        if (is_null(R[o.p1])) put(o.p2, Value());
        else if (R[o.p1].t == T_INT) put(o.p2, Value::integer(~R[o.p1].i));
        else goto generic;
        break;
      case NFCSQ_K_ADDIMM:
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        put(o.p1, Value::integer(static_cast<std::int64_t>(static_cast<std::uint64_t>(R[o.p1].i) + static_cast<std::uint64_t>(static_cast<std::int64_t>(o.p2)))));
        break;
      case NFCSQ_K_MUSTBEINT:
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        break;
      case NFCSQ_K_REALAFF:
        if (!load(o.p1)) goto generic;
        if (R[o.p1].t == T_INT) put(o.p1, Value::number(static_cast<double>(R[o.p1].i)));
        break;
      case NFCSQ_K_EQ: case NFCSQ_K_NE: case NFCSQ_K_LT: case NFCSQ_K_LE: case NFCSQ_K_GT: case NFCSQ_K_GE: {
        // r[P3] against r[P1]; the jump tables of SQLite (sqlite3aLTb, sqlite3aEQb, sqlite3aGTb) by the kind
        static const bool lt_jump[6] = {false, true, true, true, false, false};  // EQ NE LT LE GT GE
        static const bool eq_jump[6] = {true, false, false, true, false, true};
        static const bool gt_jump[6] = {false, true, false, false, true, true};
        if (!load(o.p1) || !load(o.p3)) goto generic;
        const Value &In1 = R[o.p1], &In3 = R[o.p3];
        int ki = o.kind - NFCSQ_K_EQ;
        int res;
        if (In1.t == T_INT && In3.t == T_INT) {  // the common case: no iCompare when it jumps (as SQLite)
          res = cmp3(In3.i, In1.i);
          if (res > 0 ? gt_jump[ki] : res < 0 ? lt_jump[ki] : eq_jump[ki]) { next = o.p2; break; }
          carry.iCompare = res;
          break;
        }
        if (is_null(In1) || is_null(In3)) {
          if (o.p5 & NFCSQ_NULLEQ) {
            if (is_null(In1) && is_null(In3) && In3.t != T_FALSE) res = 0;
            else res = is_null(In3) ? -1 : 1;
          } else {
            if (o.p5 & NFCSQ_JUMPIFNULL) { next = o.p2; break; }
            carry.iCompare = 1;
            break;
          }
        } else if (In1.t == T_FLT && In3.t == T_FLT) {
          res = cmp3(In3.d, In1.d);
        } else if (In1.t == T_STR && In3.t == T_STR && o.text_cmp) {
          std::string_view s3 = In3.s()->view(), s1 = In1.s()->view();
          std::size_t m = s3.size() < s1.size() ? s3.size() : s1.size();
          int c = m ? std::memcmp(s3.data(), s1.data(), m) : 0;
          res = c != 0 ? (c < 0 ? -1 : 1) : cmp3(s3.size(), s1.size());
        } else {
          goto generic;
        }
        carry.iCompare = res;
        if (res > 0 ? gt_jump[ki] : res < 0 ? lt_jump[ki] : eq_jump[ki]) next = o.p2;
        break;
      }
      case NFCSQ_K_ELSEEQ: if (carry.iCompare == 0) next = o.p2; break;
      case NFCSQ_K_JUMP: next = carry.iCompare < 0 ? o.p1 : carry.iCompare == 0 ? o.p2 : o.p3; break;
      case NFCSQ_K_AND: case NFCSQ_K_OR: {
        static const unsigned char and_logic[] = {0, 0, 0, 0, 1, 2, 0, 2, 2};
        static const unsigned char or_logic[] = {0, 1, 2, 1, 1, 1, 2, 1, 2};
        if (!load(o.p1) || !load(o.p2)) goto generic;
        int v1 = truth(R[o.p1], 2), v2 = truth(R[o.p2], 2);
        if (v1 < 0 || v2 < 0) goto generic;
        int v = o.kind == NFCSQ_K_AND ? and_logic[v1 * 3 + v2] : or_logic[v1 * 3 + v2];
        put(o.p3, v == 2 ? Value() : Value::integer(v));
        break;
      }
      case NFCSQ_K_ISTRUE: {
        if (!load(o.p1)) goto generic;
        int c = truth(R[o.p1], o.p3);
        if (c < 0) goto generic;
        put(o.p2, Value::integer(c ^ static_cast<int>(o.i64)));
        break;
      }
      case NFCSQ_K_NOT: {
        if (!load(o.p1)) goto generic;
        if (is_null(R[o.p1])) { put(o.p2, Value()); break; }
        int c = truth(R[o.p1], 0);
        if (c < 0) goto generic;
        put(o.p2, Value::integer(!c));
        break;
      }
      case NFCSQ_K_IF: case NFCSQ_K_IFNOT: {
        if (!load(o.p1)) goto generic;
        int c = truth(R[o.p1], o.kind == NFCSQ_K_IF ? o.p3 : !o.p3);
        if (c < 0) goto generic;
        if (o.kind == NFCSQ_K_IFNOT) c = !c;
        if (c) next = o.p2;
        break;
      }
      case NFCSQ_K_ISNULL:
        if (!load(o.p1)) goto generic;
        if (is_null(R[o.p1])) next = o.p2;
        break;
      case NFCSQ_K_NOTNULL:
        if (!load(o.p1)) goto generic;
        if (!is_null(R[o.p1])) next = o.p2;
        break;
      case NFCSQ_K_ZEROORNULL:
        if (!load(o.p1) || !load(o.p3)) goto generic;
        put(o.p2, is_null(R[o.p1]) || is_null(R[o.p3]) ? Value() : Value::integer(0));
        break;
      case NFCSQ_K_IFPOS: {
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        std::int64_t v = R[o.p1].i;
        if (v > 0) {
          put(o.p1, Value::integer(static_cast<std::int64_t>(static_cast<std::uint64_t>(v) - static_cast<std::uint64_t>(static_cast<std::int64_t>(o.p3)))));
          next = o.p2;
        }
        break;
      }
      case NFCSQ_K_IFNOTZERO: {
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        std::int64_t v = R[o.p1].i;
        if (v) {
          if (v > 0) put(o.p1, Value::integer(v - 1));
          next = o.p2;
        }
        break;
      }
      case NFCSQ_K_DECRJZ: {
        if (!load(o.p1) || R[o.p1].t != T_INT) goto generic;
        std::int64_t v = R[o.p1].i;
        if (v > std::numeric_limits<std::int64_t>::min()) --v;
        put(o.p1, Value::integer(v));
        if (v == 0) next = o.p2;
        break;
      }
      case NFCSQ_K_FUNCTION: {
        // A function written in nfcast of this State: called here with the registers as its arguments.
        if (o.fn != reinterpret_cast<void*>(&sql_trampoline) || static_cast<SqlFunc*>(o.fn_data)->S != &S) goto generic;
        for (int k = 0; k < o.argc; ++k)
          if (!load(o.p2 + k)) goto generic;
        Value* base = S.top;
        if (base + o.argc + 256 > S.stack_end) S.rt_error("stack overflow");
        Value fn = S.pinned(static_cast<SqlFunc*>(o.fn_data)->pin);
        base[0] = fn;
        for (int k = 0; k < o.argc; ++k) base[1 + k] = R[o.p2 + k].t == T_FALSE ? Value() : R[o.p2 + k];
        S.top = base + 1 + o.argc;
        Rets res;
        call_value(S, fn, base + 1, o.argc, res, nullptr);
        S.top = base;
        Value v;
        if (!script_to_register(res.first(), &v))
          fail(SQLITE_ERROR, std::string("bad result of an SQL function (") + State::type_name(res.first()) + ")");
        put(o.p3, v);
        ++b.stats.script_calls;
        break;
      }
      case NFCSQ_K_NOOP: break;
      default: goto generic;
    }
  done:
    ++b.stats.native;
    pc = next;
    continue;
  generic:
    if (o.kind != NFCSQ_K_GENERIC) ++b.stats.bailouts;
    ++b.stats.generic;
    flush_for(o);
    cur = pc;
    rc = nfcsq_step1(st, &carry, pc, &next);
    b.stats.sub_steps += carry.frame_steps;
    count_frames(cur);
    carry.frame_steps = 0;
#ifdef NFCAST_COUNT_NODES
    frames_seen = 0;
#endif
    if (rc == NFCSQ_STEPPED_RC || rc == SQLITE_DONE || rc == SQLITE_ROW) count_data(cur);
    stale_after(ops[cur]);
    if (rc == NFCSQ_STEPPED_RC) {
      pc = next;
      continue;
    }
    if (rc == SQLITE_DONE) break;
    if (rc == SQLITE_ROW) {  // an OP_ResultRow run by SQLite (not normally): the row is in aMem
      std::fill(rs.begin(), rs.end(), R_STALE);
      ndirty = 0;
      row(f, o, out);
      pc = next;
      continue;
    }
    // SQLITE_ERROR: SQLite aborted the statement.
    if ((nfcsq_rc(st) & 0xff) == SQLITE_SCHEMA && rows == 0) {
      started = false;
      nfcsq_end(st, SQLITE_ERROR);
      S.top = R;
      return false;
    }
    sql_error(nfcsq_errmsg(st));
  }
  started = false;
  rc = nfcsq_end(st, SQLITE_DONE);
  S.top = R;
  if (rc != SQLITE_OK) S.error(S.strv(sqlite3_errmsg(b.db)));
  return true;
}

}  // namespace

int SqlBody::exec(Frame& f) {
  State& S = *f.S;
  // The errors of a statement are SQLite's messages, without a position (the statement has no lines).
  if (running) S.error(S.strv("the statement is already running"));
  for (int k = 0; k < f.nva; ++k) {
    Value v;
    if (!script_to_register(f.va[k], &v))
      S.error(S.strv("bad parameter #" + std::to_string(k + 1) + " (nil, boolean, number, string or blob expected, got " +
                     State::type_name(f.va[k]) + ")"));
    f.va[k] = v;
  }
  if (f.nva > nvar)
    S.error(S.strv("too many parameters (the statement has " + std::to_string(nvar) + ", got " + std::to_string(f.nva) + ")"));
  Table* out = nullptr;
  if (!sink) {
    out = S.new_table();
    f.base[0] = Value::table(out);  // rooted in the frame's slot
  }
  Value* top = S.top;
  running = true;
  ++stats.runs;
  try {
    for (int tries = 0;; ++tries) {
      Machine m(S, *this);
      if (m.run(f, out)) break;
      // The schema changed: a new program for the same SQL, as sqlite3_step does (SQLITE_MAX_SCHEMA_RETRY times).
      if (tries >= 50) S.error(S.strv("database schema has changed"));
      if (nfcsq_reprepare(st) != SQLITE_OK) S.error(S.strv(sqlite3_errmsg(db)));
      ++stats.reprepares;
      if (const char* why = snapshot(S, f.cl->proto)) S.error(S.strv(std::string("refused: ") + why));
    }
  } catch (...) {
    running = false;
    S.top = top;
    throw;
  }
  running = false;
  S.top = top;
  f.rets->push(out ? Value::table(out) : Value());
  return C_RETURN;
}

namespace {

SqlBody* body_of(const Value& fn) {
  if (!fn.is_closure()) return nullptr;
  Node* n = fn.closure()->proto->body;
  return n && n->node_kind() == kSqlBodyKind ? static_cast<SqlBody*>(n) : nullptr;
}

}  // namespace

Closure* sql_load(State& S, sqlite3* db, std::string_view sql, std::string* err) {
  sqlite3_stmt* st = nullptr;
  const char* tail = nullptr;
  int rc = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &st, &tail);
  if (rc != SQLITE_OK) {
    if (err) *err = sqlite3_errmsg(db);
    return nullptr;
  }
  if (!st) {
    if (err) *err = "no SQL statement";
    return nullptr;
  }
  for (const char* t = tail; t && t < sql.data() + sql.size(); ++t) {
    if (*t != ' ' && *t != '\t' && *t != '\n' && *t != '\r' && *t != ';') {
      sqlite3_finalize(st);
      if (err) *err = "more than one SQL statement";
      return nullptr;
    }
  }
  Proto* p = new Proto();
  SqlBody* body = p->make<SqlBody>();
  body->db = db;
  body->st = st;
  p->chunk = "sql";
  p->name = "SQL statement";
  p->nparams = 0;
  p->vararg = true;
  p->nslots = 1;
  p->body = body;
  if (const char* why = body->snapshot(S, p)) {
    if (err) *err = std::string("refused: ") + why;
    p->release();
    return nullptr;
  }
  Closure* cl = new_closure(S, p, 0);
  p->release();  // the closure holds the only reference now
  return cl;
}

bool sql_is_statement(const Value& fn) { return body_of(fn) != nullptr; }

void sql_run(State& S, const Value& fn, const Value* args, int n, const std::function<void(const Value*, int)>& row) {
  SqlBody* b = body_of(fn);
  if (!b) S.rt_error("sql_run: not an SQL statement");
  const std::function<void(const Value*, int)>* saved = b->sink;
  b->sink = &row;
  Rets out;
  try {
    S.call(fn, args, n, out);
  } catch (...) {
    b->sink = saved;
    throw;
  }
  b->sink = saved;
}

SqlStats sql_stats(const Value& fn) {
  SqlBody* b = body_of(fn);
  return b ? b->stats : SqlStats();
}

std::string sql_listing(const Value& fn) {
  SqlBody* b = body_of(fn);
  if (!b) return std::string();
  std::string s;
  for (int pc = 0; pc < b->nop; ++pc) {
    const nfcsq_op& o = b->ops[pc];
    char line[160];
    std::snprintf(line, sizeof line, "%4d %-14s %4d %4d %4d  %s\n", pc, o.name ? o.name : "?", o.p1, o.p2, o.p3,
                  o.kind == NFCSQ_K_GENERIC ? "sqlite" : "nfcast");
    s += line;
  }
  return s;
}

Value sql_blob(State& S, std::string_view bytes) { return Value::host(S.new_host<SqlBlob>(bytes)); }

bool sql_blob_bytes(const Value& v, std::string_view* out) {
  if (!is_blob(v)) return false;
  *out = static_cast<SqlBlob*>(v.hostobj())->bytes;
  return true;
}

bool sql_create_function(State& S, sqlite3* db, const char* name, int nargs, const Value& fn, std::string* err) {
  SqlFunc* fd = new SqlFunc{&S, S.pin(fn)};
  int rc = sqlite3_create_function_v2(db, name, nargs, SQLITE_UTF8, fd, &sql_trampoline, nullptr, nullptr, &sql_func_destroy);
  if (rc != SQLITE_OK) {  // SQLite called the destructor already
    if (err) *err = sqlite3_errmsg(db);
    return false;
  }
  return true;
}

// ---- the script library -----------------------------------------------------------------------------------------------------
namespace {

const char kDbKey = 0;

struct SqlDb : HostObject {
  sqlite3* db = nullptr;
  SqlDb() {}  // a user-provided constructor: `new SqlDb()` value-initialized through a zeroed temporary Path B's SSA route refused
  ~SqlDb() override {
    if (db) sqlite3_close_v2(db);
  }
  const void* type_key() const override { return &kDbKey; }
  HostMember* member(State& S, String* name) override;
  std::string describe() const override { return db ? "sql database" : "sql database (closed)"; }
};

sqlite3* open_db(State& S, HostObject* self) {
  SqlDb* d = static_cast<SqlDb*>(self);
  if (!d->db) S.rt_error("the database is closed");
  return d->db;
}

std::string_view str_arg(State& S, Args a, int i, const char* fname) {
  if (i >= a.n || a.v[i].t != T_STR)
    S.arg_error(i + 1, fname, std::string("string expected, got ") + (i >= a.n ? "no value" : State::type_name(a.v[i])));
  return a.v[i].s()->view();
}

struct DbMethod : HostMember {
  explicit DbMethod(int w) : which(w) { is_method = true; }
  int which;
  Value get(State&, HostObject*) override { return Value(); }
  void set(State& S, HostObject*, const Value&) override { S.rt_error("cannot assign to a method of a database"); }
  void call(State& S, HostObject* self, Args a, Rets& r) override;
};

// db:rows when the machine refuses the program: sqlite3_step.
void rows_by_sqlite(State& S, sqlite3* db, std::string_view sql, Args a, Rets& r) {
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &st, nullptr) != SQLITE_OK || !st) {
    std::string msg = st ? sqlite3_errmsg(db) : "no SQL statement";
    sqlite3_finalize(st);
    S.error(S.strv(msg));
  }
  std::unique_ptr<sqlite3_stmt, int (*)(sqlite3_stmt*)> guard(st, &sqlite3_finalize);
  for (int k = 1; k < a.n; ++k) {
    Value v;
    if (!script_to_register(a.v[k], &v)) S.arg_error(k + 1, "rows", "nil, boolean, number, string or blob expected");
    nfcsq_val x;
    to_sql(v, &x);
    switch (x.type) {
      case NFCSQ_INT: sqlite3_bind_int64(st, k, x.i); break;
      case NFCSQ_REAL: sqlite3_bind_double(st, k, x.r); break;
      case NFCSQ_TEXT: sqlite3_bind_text(st, k, x.z, x.n, SQLITE_TRANSIENT); break;
      case NFCSQ_BLOB: sqlite3_bind_blob(st, k, x.z, x.n, SQLITE_TRANSIENT); break;
      default: sqlite3_bind_null(st, k); break;
    }
  }
  Table* out = S.new_table();
  S.extra_roots.push_back(Value::table(out));
  std::int64_t n = 0;
  int rc;
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    int nc = sqlite3_column_count(st);
    Table* row = S.new_table(static_cast<std::uint32_t>(nc), 1);
    for (int c = 0; c < nc; ++c) {
      nfcsq_val v;
      nfcsq_value(sqlite3_column_value(st, c), &v);
      Value x = to_value(S, v);
      if (!x.is_nil()) row->set_int(S, c + 1, x);
    }
    row->set_str(S, S.str("n"), Value::integer(nc));
    out->set_int(S, ++n, Value::table(row));
  }
  S.extra_roots.pop_back();
  if (rc != SQLITE_DONE) S.error(S.strv(sqlite3_errmsg(db)));
  r.push(Value::table(out));
}

void DbMethod::call(State& S, HostObject* self, Args a, Rets& r) {
  switch (which) {
    case 0: {  // exec
      std::string sql(str_arg(S, a, 0, "exec"));
      char* msg = nullptr;
      if (sqlite3_exec(open_db(S, self), sql.c_str(), nullptr, nullptr, &msg) != SQLITE_OK) {
        std::string m = msg ? msg : "error";
        sqlite3_free(msg);
        S.error(S.strv(m));
      }
      return;
    }
    case 1: {  // prepare
      std::string err;
      Closure* cl = sql_load(S, open_db(S, self), str_arg(S, a, 0, "prepare"), &err);
      if (!cl) S.error(S.strv(err));
      r.push(Value::function(cl));
      return;
    }
    case 2: {  // rows
      std::string_view sql = str_arg(S, a, 0, "rows");
      std::string err;
      Closure* cl = sql_load(S, open_db(S, self), sql, &err);
      if (!cl) {
        if (err.rfind("refused: ", 0) == 0) return rows_by_sqlite(S, open_db(S, self), sql, a, r);
        S.error(S.strv(err));
      }
      S.extra_roots.push_back(Value::function(cl));
      Rets out;
      try {
        S.call(Value::function(cl), a.v + 1, a.n - 1, out);
      } catch (...) {
        S.extra_roots.pop_back();
        throw;
      }
      S.extra_roots.pop_back();
      r.push(out.first());
      return;
    }
    case 3: {  // func
      std::string name(str_arg(S, a, 0, "func"));
      std::int64_t n = 0;
      if (a.n < 2 || !to_integer(a.v[1], &n)) S.arg_error(2, "func", "number expected");
      if (a.n < 3 || a.v[2].t != T_FUN) S.arg_error(3, "func", "function expected");
      std::string err;
      if (!sql_create_function(S, open_db(S, self), name.c_str(), static_cast<int>(n), a.v[2], &err)) S.error(S.strv(err));
      return;
    }
    default: {  // close
      SqlDb* d = static_cast<SqlDb*>(self);
      if (d->db) sqlite3_close_v2(d->db);
      d->db = nullptr;
      return;
    }
  }
}

DbMethod db_exec(0), db_prepare(1), db_rows(2), db_func(3), db_close(4);

HostMember* SqlDb::member(State&, String* name) {
  std::string_view n = name->view();
  if (n == "exec") return &db_exec;
  if (n == "prepare") return &db_prepare;
  if (n == "rows") return &db_rows;
  if (n == "func") return &db_func;
  if (n == "close") return &db_close;
  return nullptr;
}

void lib_open(State& S, Args a, Rets& r, Native&) {
  std::string path(str_arg(S, a, 0, "open"));
  sqlite3* db = nullptr;
  int rc = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, nullptr);
  if (rc != SQLITE_OK) {
    std::string msg = db ? sqlite3_errmsg(db) : sqlite3_errstr(rc);
    sqlite3_close_v2(db);
    S.error(S.strv(msg));
  }
  SqlDb* d = S.new_host<SqlDb>();
  d->db = db;
  r.push(Value::host(d));
}

void lib_blob(State& S, Args a, Rets& r, Native&) {
  std::string_view bytes = str_arg(S, a, 0, "blob");
  count_bytes(bytes.size(), bytes.size());
  r.push(sql_blob(S, bytes));
}

void lib_stats(State& S, Args a, Rets& r, Native&) {
  if (a.n < 1 || !sql_is_statement(a.v[0])) S.arg_error(1, "stats", "SQL statement expected");
  SqlStats st = sql_stats(a.v[0]);
  Table* t = S.new_table(0, 9);
  const struct {
    const char* k;
    std::uint64_t v;
  } f[] = {{"runs", st.runs}, {"native", st.native}, {"generic", st.generic}, {"bailouts", st.bailouts},
           {"flushes", st.flushes}, {"loads", st.loads}, {"rows", st.rows}, {"script_calls", st.script_calls},
           {"reprepares", st.reprepares}, {"sub_steps", st.sub_steps}};
  for (const auto& e : f) t->set_str(S, S.str(e.k), Value::integer(static_cast<std::int64_t>(e.v)));
  r.push(Value::table(t));
}

void lib_listing(State& S, Args a, Rets& r, Native&) {
  if (a.n < 1 || !sql_is_statement(a.v[0])) S.arg_error(1, "listing", "SQL statement expected");
  r.push(S.strv(sql_listing(a.v[0])));
}

}  // namespace

void open_sql(State& S) {
  Table* t = S.new_table();
  S.globals->set_str(S, S.str("sql"), Value::table(t));
  register_function(S, t, "sql.", "open", lib_open);
  register_function(S, t, "sql.", "blob", lib_blob);
  register_function(S, t, "sql.", "stats", lib_stats);
  register_function(S, t, "sql.", "listing", lib_listing);
}

}  // namespace nfcast
