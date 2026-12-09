// nfcpoly SQL test: SQL statements run by nfcast's SQLite bytecode machine from every language (lib/poly/nfcpoly_sql.hpp). Exit
// status 0 when every check passes. Run by tests/poly/run.sh with TEST_RUBY / TEST_LUA / TEST_PYTHON / TEST_AST / TEST_JS /
// TEST_GO for the languages linked in.
//
// 1. The ledger example, tests/poly/sql/ledger.{rb,lua,py,js,go}, in each language (Lua's for Lua and for ast): what it says
//    must equal tests/poly/sql/ledger.out, the same text for every language.
// 2. One database shared by every language of one Context: each language registers an SQL function and runs a statement that
//    calls the functions of all the languages before it.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "nfcpoly.hpp"
#include "nfcpoly_sql.hpp"

using nfcpoly::Context;
using nfcpoly::Value;

static int failures = 0, checks = 0;
static void check(bool ok, const std::string& what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL %s\n", what.c_str());
  }
}

// A value as the ledger's output writes it, whatever the language it came from.
static std::string render(const Value& v) {
  if (v.is_nil()) return "NULL";
  if (v.is_bool()) return v.as<bool>() ? "true" : "false";
  if (v.is_int()) return std::to_string(v.as<long long>());
  if (v.is_float()) {
    char b[64];
    std::snprintf(b, sizeof b, "%.17g", v.as<double>());
    std::string s = b;
    if (s.find_first_of(".en") == std::string::npos) s += ".0";
    return s;
  }
  if (v.is_string()) return "'" + v.as<std::string>() + "'";
  if (v.is_array()) {
    std::string s = "[";
    bool first = true;
    for (const Value& e : v.as<std::vector<Value>>()) {
      s += (first ? "" : ", ") + render(e);
      first = false;
    }
    return s + "]";
  }
  return "<" + v.class_name() + ">";
}

static std::string read_file(const std::string& path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

struct Lang {
  const char* name;  // as eval takes it
  const char* file;  // the ledger in that language
};

static const Lang kLangs[] = {
#ifdef TEST_RUBY
    {"ruby", "ledger.rb"},
#endif
#ifdef TEST_LUA
    {"lua", "ledger.lua"},
#endif
#ifdef TEST_AST
    {"ast", "ledger.lua"},
#endif
#ifdef TEST_PYTHON
    {"python", "ledger.py"},
#endif
#ifdef TEST_JS
    {"js", "ledger.js"},
#endif
#ifdef TEST_GO
    {"go", "ledger.go"},
#endif
};

static void ledger(const Lang& l, const std::string& dir, const std::string& expected) {
  std::string out;
  {
    Context ctx;
    nfcpoly::bind_sql(ctx);
    ctx.bind_fn("say", [&out](const std::string& label, Value v) { out += label + ": " + render(v) + "\n"; });
    try {
      ctx.eval_void(l.name, read_file(dir + "/" + l.file));
    } catch (const std::exception& e) {
      out += std::string("uncaught: ") + e.what() + "\n";
    }
  }
  check(out == expected, std::string("ledger in ") + l.name + ":\n" + out);
}

// Every language registers a function and runs a statement over the functions so far, on one database that the first one made.
static void shared(const std::vector<Lang>& langs) {
  Context ctx;
  nfcpoly::bind_sql(ctx);
  Value db;
  ctx.bind_fn("share", [&db](Value v) { db = v; });
  ctx.bind_fn("shared", [&db]() { return db; });
  std::vector<std::string> fns;
  for (std::size_t k = 0; k < langs.size(); ++k) {
    std::string L = langs[k].name;
    bool lua = L == "lua" || L == "ast", rb = L == "ruby", py = L == "python", js = L == "js", go = L == "go";
    std::string fn = "f_" + L;  // f_<lang>(x) = x + (k + 1) * 100
    std::string add = std::to_string((k + 1) * 100);
    std::string code;
    if (k == 0) {
      code = go ? "share(NewSqlDb(\":memory:\"))\n" : py ? "share(SqlDb(\":memory:\"))\n" : js ? "share(new SqlDb(\":memory:\"));\n"
                                                                                                 : "share(SqlDb.new(\":memory:\"))\n";
    }
    std::string db_expr = go ? "shared().(*SqlDb)" : "shared()";
    if (rb) code += "shared.func('" + fn + "', 1, ->(x) { x + " + add + " })\n";
    if (lua) code += "shared():func('" + fn + "', 1, function(x) return x + " + add + " end)\n";
    if (py) code += "shared().func('" + fn + "', 1, lambda x: x + " + add + ")\n";
    if (js) code += "shared().func('" + fn + "', 1, (x) => x + " + add + ");\n";
    if (go) code += db_expr + ".Func(\"" + fn + "\", 1, func(x int) int { return x + " + add + " })\n";
    fns.push_back(fn);
    // SELECT f_a(1) + f_b(1) + ... : every function so far, each in its own language
    std::string sql = "SELECT ";
    for (std::size_t j = 0; j < fns.size(); ++j) sql += (j ? " + " : "") + fns[j] + "(1)";
    long long want = 0;
    for (std::size_t j = 0; j <= k; ++j) want += 1 + static_cast<long long>(j + 1) * 100;
    if (go) code += db_expr + ".Rows(\"" + sql + "\")";
    else if (lua) code += "return shared():rows('" + sql + "')";
    else if (rb) code += "shared.rows('" + sql + "')";
    else code += "shared().rows('" + sql + "')";
    std::string got;
    try {
      got = render(ctx.eval_value(langs[k].name, code));
    } catch (const std::exception& e) {
      got = std::string("error: ") + e.what();
    }
    check(got == "[[" + std::to_string(want) + "]]", "shared database, " + L + " calls " + std::to_string(k + 1) + " functions: " + got);
  }
  // An error of one language's function is the SQL error of a statement another language runs.
  if (!langs.empty()) {
    std::string L0 = langs[0].name;
    std::string L1 = langs.back().name;
    std::string reg = L0 == "ruby" ? "shared.func('boom', 0, -> { raise 'boom in ruby' })"
                      : (L0 == "lua" || L0 == "ast") ? "shared():func('boom', 0, function() error('boom in lua') end)"
                      : L0 == "python" ? "def _boom():\n    raise ValueError('boom in python')\nshared().func('boom', 0, _boom)"
                      : L0 == "js" ? "shared().func('boom', 0, () => { throw new Error('boom in js'); })"
                      : "shared().(*SqlDb).Func(\"boom\", 0, func() int { panic(\"boom in go\") })";
    try {
      ctx.eval_void(langs[0].name, reg);
      std::string call = L1 == "go" ? "shared().(*SqlDb).Rows(\"SELECT boom()\")"
                         : (L1 == "lua" || L1 == "ast") ? "return shared():rows('SELECT boom()')"
                         : L1 == "ruby" ? "shared.rows('SELECT boom()')" : "shared().rows('SELECT boom()')";
      std::string msg;
      try {
        ctx.eval_void(langs.back().name, call);
      } catch (const std::exception& e) {
        msg = e.what();
      }
      check(msg.find("boom in ") != std::string::npos, "an error of a " + L0 + " SQL function reaches " + L1 + ": " + msg);
    } catch (const std::exception& e) {
      check(false, std::string("registering boom: ") + e.what());
    }
  }
}

int main(int argc, char** argv) {
  std::string dir = argc > 1 ? argv[1] : "tests/poly/sql";
  std::string expected = read_file(dir + "/ledger.out");
  check(!expected.empty(), "ledger.out is there");
  std::vector<Lang> langs(std::begin(kLangs), std::end(kLangs));
  for (const Lang& l : langs) ledger(l, dir, expected);
  shared(langs);
  std::string names;
  for (const Lang& l : langs) names += std::string(names.empty() ? "" : " ") + l.name;
  std::printf("%d checks, %d failures (%s)\n", checks, failures, names.c_str());
  return failures ? 1 : 0;
}
