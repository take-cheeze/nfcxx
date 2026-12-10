// nfcpoly: maps (a Ruby Hash, a Lua table, a Python dict, a JavaScript object, a Go map[string]any) crossing between the host
// and every language, and the JSON document (nfcpoly::Json, Context::enable_json: json.decode / json.parse / json.encode, and the JSON5 and JSON Lines
// forms: decode5 / parse5 / encode5, decode_lines / parse_lines / encode_lines).
// Built by tests/poly/run.sh next to host.cpp with the same TEST_* macros; exit status 0 when every check passes.
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "nfcpoly.hpp"

using nfcpoly::Context;
using nfcpoly::Json;
using nfcpoly::Value;

static int failures = 0, checks = 0;
static const char* g_lang = "";
#define CHECK(...)                                                                \
  do {                                                                            \
    ++checks;                                                                     \
    if (!(__VA_ARGS__)) {                                                         \
      std::printf("FAIL [%s] line %d: %s\n", g_lang, __LINE__, #__VA_ARGS__);     \
      ++failures;                                                                 \
    }                                                                             \
  } while (0)

template <class F>
static bool throws(F f, const char* what) {
  try {
    f();
  } catch (const std::exception& e) {
    if (what && std::string(e.what()).find(what) == std::string::npos) {
      std::printf("  (message was: %s)\n", e.what());
      return false;
    }
    return true;
  }
  return false;
}

static const char* kDoc =
    "{\"name\": \"poly\", \"n\": 3, \"pi\": 3.25, \"ok\": true, \"none\": null,\n"
    " \"items\": [{\"id\": 1, \"tag\": \"a\"}, {\"id\": 2, \"tag\": \"b\"}, {\"id\": 3, \"tag\": \"c\"}],\n"
    " \"nested\": {\"deep\": {\"x\": [10, 20, 30]}}, \"a/b\": 1, \"m~n\": 2}";

// ---- the document itself, from C++ ----------------------------------------------------------------------------------
static void host_checks() {
  g_lang = "host";
  Json d = Json::parse(kDoc);
  CHECK(d.type() == Json::Obj && d.size() == 9);
  CHECK(d.get("name").string() == "poly");
  CHECK(d.get("n").type() == Json::Int && d.get("n").integer() == 3);
  CHECK(d.get("pi").type() == Json::Num && d.get("pi").number() == 3.25);
  CHECK(d.get("ok").boolean() && d.get("none").is_null());
  CHECK(d.get("items").size() == 3 && d.get("items").at(2).get("tag").string() == "c");
  CHECK(d.pointer("/nested/deep/x/1").integer() == 20);
  CHECK(d.pointer("/a~1b").integer() == 1 && d.pointer("/m~0n").integer() == 2);
  CHECK(d.pointer("").size() == 9);
  CHECK(throws([&] { d.pointer("/items/3"); }, "out of range"));
  CHECK(throws([&] { d.pointer("/items/01"); }, "not an array index"));
  CHECK(throws([&] { d.pointer("/nope"); }, "no member 'nope'"));
  CHECK(throws([&] { d.pointer("/n/x"); }, "goes into a integer"));
  CHECK(throws([&] { d.get("n").string(); }, "expected a string, got integer"));
  CHECK(!d.find("missing").has_value());
  std::vector<std::string> keys = d.keys();
  CHECK(keys.size() == 9 && keys[0] == "name" && keys[8] == "m~n" && d.key(5) == "items");
  CHECK(d.get("nested").encode() == "{\"deep\":{\"x\":[10,20,30]}}");

  // a node keeps its document: the root can go
  Json x;
  {
    Json tmp = Json::parse("{\"a\": [1, {\"b\": \"kept\"}]}");
    x = tmp.pointer("/a/1/b");
  }
  CHECK(x.string() == "kept");

  // value(): one pass to plain values
  Value v = d.value();
  CHECK(v.is_map());
  auto items = d.get("items").value().as<std::vector<std::map<std::string, Value>>>();
  CHECK(items.size() == 3 && items[1]["id"].as<int>() == 2 && items[1]["tag"].as<std::string>() == "b");
  CHECK(d.get("nested").get("deep").value().as<std::map<std::string, std::vector<int>>>()["x"][2] == 30);

  // numbers
  Json nums = Json::parse("[0, -0, 9223372036854775807, -9223372036854775808, 9223372036854775808, 1e2, 1.5e-3, -0.0, 12345678901234567890]");
  CHECK(nums.at(0).type() == Json::Int && nums.at(1).type() == Json::Int);
  CHECK(nums.at(2).integer() == 9223372036854775807LL && nums.at(3).integer() == -9223372036854775807LL - 1);
  CHECK(nums.at(4).type() == Json::Num && nums.at(4).number() == 9223372036854775808.0);  // past int64: a double
  CHECK(nums.at(5).type() == Json::Num && nums.at(5).integer() == 100);  // a whole double reads as an integer
  CHECK(nums.at(6).number() == 1.5e-3 && std::signbit(nums.at(7).number()));
  CHECK(nums.encode() == "[0,0,9223372036854775807,-9223372036854775808,9.223372036854776e+18,100.0,0.0015,-0.0,1.2345678901234567e+19]");

  // strings: escapes, \u, surrogate pairs, a lone surrogate, raw UTF-8
  Json s = Json::parse("[\"a\\\"b\\\\c\\/d\\b\\f\\n\\r\\t\", \"\\u00e9\\u4e2d\\ud83d\\ude00\", \"\\ud800x\", \"\xc3\xa9\xe4\xb8\xad\"]");
  CHECK(s.at(0).string() == "a\"b\\c/d\b\f\n\r\t");
  CHECK(s.at(1).string() == "\xc3\xa9\xe4\xb8\xad\xf0\x9f\x98\x80");
  CHECK(s.at(2).string() == "\xef\xbf\xbdx");
  CHECK(s.at(3).string() == "\xc3\xa9\xe4\xb8\xad");
  CHECK(s.at(0).encode() == "\"a\\\"b\\\\c/d\\b\\f\\n\\r\\t\"");
  CHECK(Json::parse("\"\\u0001\"").encode() == "\"\\u0001\"");

  // errors, with the position
  CHECK(throws([] { Json::parse("{\"a\": 1,}"); }, "unexpected '}' at line 1, column 9"));
  CHECK(throws([] { Json::parse("[1,\n 2,\n x]"); }, "unexpected 'x' at line 3, column 2"));
  CHECK(throws([] { Json::parse("[1, 2"); }, "unexpected end of input"));
  CHECK(throws([] { Json::parse("01"); }, "unexpected '1'"));
  CHECK(throws([] { Json::parse("1."); }, "bad number"));
  CHECK(throws([] { Json::parse("\"a\nb\""); }, "control character"));
  CHECK(throws([] { Json::parse("\"\xff\""); }, "invalid UTF-8"));
  CHECK(throws([] { Json::parse("\"\\x\""); }, "bad escape"));
  CHECK(throws([] { Json::parse("[1] 2"); }, "unexpected '2'"));
  CHECK(throws([] { Json::parse("nul"); }, "unexpected 'n'"));
  CHECK(throws([] { Json::parse(std::string(1001, '[') + std::string(1001, ']')); }, "nested too deeply"));
  CHECK(Json::parse(std::string(999, '[') + std::string(999, ']')).size() == 1);

  // repeated keys: the last one wins, in find() and in value()
  Json dup = Json::parse("{\"k\": 1, \"k\": 2}");
  CHECK(dup.get("k").integer() == 2 && dup.size() == 2);

  // keys are stored once: 1000 records of the same three keys take less than the text
  std::string rec = "[";
  for (int k = 0; k < 1000; ++k) rec += std::string(k ? "," : "") + "{\"identifier\":" + std::to_string(k) + ",\"description\":null,\"category\":true}";
  rec += "]";
  Json recs = Json::parse(rec);
  CHECK(recs.size() == 1000 && recs.at(999).get("identifier").integer() == 999);
  CHECK(recs.memory() < rec.size() + 4 * 16 * 1000 + 1024 && recs.memory() > 4 * 16 * 1000);

  // encoding host values
  std::map<std::string, std::vector<double>> m{{"a", {1, 0.5}}, {"b", {}}};
  CHECK(nfcpoly::json_encode(Value(nfcpoly::detail::Conv<decltype(m)>::to(nullptr, m))) == "{\"a\":[1.0,0.5],\"b\":[]}");
  CHECK(throws([] { nfcpoly::json_encode(Value(nfcpoly::detail::Var::real(NAN))); }, "NaN cannot be encoded"));
  CHECK(nfcpoly::json_decode("[1, \"x\"]").as<std::vector<Value>>()[1].as<std::string>() == "x");

  // JSON5 (https://spec.json5.org): the example of its home page, and more
  const char* t5 = R"(// a comment
{
  unquoted: 'and you can quote me on that',
  singleQuotes: 'I can use "double quotes" here',
  lineBreaks: "Look, Mom! \
No \\n's!",
  hexadecimal: 0xdecaf,
  leadingDecimalPoint: .8675309, andTrailing: 8675309.,
  positiveSign: +1,
  trailingComma: 'in objects', andIn: ['arrays',],
  "backwardsCompatible": "with JSON",
  /* block */ inf: -Infinity, nan: NaN, esc: '\x41\v\0\'', $_a1: 1,
}
)";
  Json j5 = Json::parse_json5(t5);
  CHECK(j5.get("unquoted").string() == "and you can quote me on that");
  CHECK(j5.get("singleQuotes").string() == "I can use \"double quotes\" here");
  CHECK(j5.get("lineBreaks").string() == "Look, Mom! No \\n's!");
  CHECK(j5.get("hexadecimal").integer() == 0xdecaf);
  CHECK(j5.get("leadingDecimalPoint").number() == .8675309);
  CHECK(j5.get("andTrailing").number() == 8675309.0 && j5.get("andTrailing").type() == Json::Num);
  CHECK(j5.get("positiveSign").integer() == 1 && j5.get("andIn").size() == 1);
  CHECK(std::isinf(j5.get("inf").number()) && j5.get("inf").number() < 0 && std::isnan(j5.get("nan").number()));
  CHECK(j5.get("esc").string() == std::string("A\v\0'", 4) && j5.get("$_a1").integer() == 1);
  std::string e5 = j5.encode5();  // names as identifiers where they can be; NaN and Infinity as themselves
  CHECK(e5.find("unquoted:\"and you") != std::string::npos && e5.find("inf:-Infinity,nan:NaN") != std::string::npos);
  CHECK(Json::parse_json5(e5).encode5() == e5);
  CHECK(throws([&] { j5.encode(); }, "cannot be encoded (JSON5 can: encode5)"));
  CHECK(throws([] { Json::parse_json5("{a:1,,}"); }, "unexpected ','"));
  CHECK(throws([] { Json::parse_json5("01"); }, "leading zero"));
  CHECK(throws([] { Json::parse_json5("'\\1'"); }, "bad escape"));
  CHECK(throws([] { Json::parse_json5("/* x"); }, "unterminated comment"));
  CHECK(throws([] { Json::parse("{a:1}"); }, "unexpected 'a'"));  // plain JSON stays strict
  CHECK(throws([] { Json::parse("[1,]"); }, "unexpected ']'"));
  CHECK(Json::parse_json5("-0x10").integer() == -16 && Json::parse_json5("0xffffffffffffffff").number() == 18446744073709551615.0);
  CHECK(nfcpoly::json5_encode(nfcpoly::json5_decode("{a: [1, 'x', null], 'b c': true}")) == "{a:[1,\"x\",null],\"b c\":true}");

  // JSON Lines (https://jsonlines.org): one value a line, blank lines skipped, an array of them
  Json lines = Json::parse_lines("{\"a\":1}\r\n\n[1,2]\n  \"s\"  \n");
  CHECK(lines.type() == Json::Arr && lines.size() == 3 && lines.at(0).get("a").integer() == 1 && lines.at(2).string() == "s");
  CHECK(nfcpoly::json_lines_encode(lines.value()) == "{\"a\":1}\n[1,2]\n\"s\"\n");
  CHECK(Json::parse_lines("").size() == 0 && Json::parse_lines("\n\n").size() == 0);
  CHECK(throws([] { Json::parse_lines("1\n[1,\n2]\n"); }, "line 2"));  // a value does not span lines
  CHECK(throws([] { Json::parse_lines("1 2\n"); }, "unexpected '2' at line 1"));
  CHECK(nfcpoly::json_lines_encode(nfcpoly::json_lines_decode("1\n2\n")) == "1\n2\n");
  CHECK(throws([] { nfcpoly::json_lines_encode(nfcpoly::json_decode("{}")); }, "no array"));
}

// ---- every language ------------------------------------------------------------------------------------------------
struct Lg {
  const char* id;
  const char* let;     // how a snippet defines a global: printf format with the name and the expression
  const char* maplit;  // {"a": 1, "b": [1, 2], "c": {"d": "e"}}
  const char* yz;      // d.y.z, where d = json.decode('{"y": {"z": 3}}')
  const char* cfg_b;   // cfg.b, where cfg is a host map
  bool go;             // capitalized names
  bool colon;          // Lua: doc:get(...)
  bool objects;        // Json objects can cross into the language (not astro)
};

static std::string fmt(const char* f, const std::string& a, const std::string& b) {
  std::string out;
  for (const char* p = f; *p; ++p) {
    if (p[0] == '%' && p[1] == '1') out += a, ++p;
    else if (p[0] == '%' && p[1] == '2') out += b, ++p;
    else out += *p;
  }
  return out;
}

static void run_lang(const Lg& lg);
static void run(const Lg& lg) {
  try {
    run_lang(lg);
  } catch (const std::exception& e) {
    std::printf("FAIL [%s] exception: %s\n", lg.id, e.what());
    ++failures;
  }
}
static void run_lang(const Lg& lg) {
  g_lang = lg.id;
  Context ctx;
  ctx.enable_json();
  ctx.enable_json();  // twice is fine
  const char* id = lg.id;
  auto m = [&](const std::string& name) {  // a method or module function name (Go: decode_lines -> DecodeLines)
    if (!lg.go) return name;
    std::string out;
    bool up = true;
    for (char c : name) {
      if (c == '_') {
        up = true;
        continue;
      }
      out += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
      up = false;
    }
    return out;
  };
  auto jsfn = [&](const std::string& f, const std::string& arg) { return "json." + m(f) + "(" + arg + ")"; };
  auto meth = [&](const std::string& obj, const std::string& f, const std::string& args) {
    return obj + (lg.colon ? ":" : ".") + m(f) + "(" + args + ")";
  };
  auto let = [&](const std::string& name, const std::string& expr) { ctx.eval_void(id, fmt(lg.let, name, expr)); };
  auto str = [&](const std::string& s) { return lg.go ? "`" + s + "`" : "'" + s + "'"; };  // a string literal
  auto node = [&](const std::string& e) { return lg.go ? e + ".(*Json)" : e; };  // Go: get() gives `any`

  // a script map to the host
  Value mv = ctx.eval_value(id, lg.maplit);
  CHECK(mv.is_map() && !mv.is_array());
  auto mm = mv.as<std::map<std::string, Value>>();
  CHECK(mm.size() == 3 && mm["a"].as<int>() == 1 && mm["b"].as<std::vector<int>>()[1] == 2);
  CHECK(mm["c"].as<std::map<std::string, std::string>>()["d"] == "e");
  auto um = ctx.eval<std::unordered_map<std::string, Value>>(id, lg.maplit);
  CHECK(um.count("c") == 1);

  // a host map to the script
  ctx.set("cfg", std::map<std::string, int>{{"a", 1}, {"b", 2}});
  CHECK(ctx.eval<int>(id, lg.cfg_b) == 2);

  // json.encode of a script map, json.decode to script values
  std::string text = ctx.eval<std::string>(id, jsfn("encode", lg.maplit));
  Json back = Json::parse(text);
  CHECK(back.get("a").integer() == 1 && back.pointer("/b/1").integer() == 2 && back.pointer("/c/d").string() == "e");
  let("d", jsfn("decode", str("{\"y\": {\"z\": 3}}")));
  CHECK(ctx.eval<int>(id, lg.yz) == 3);
  CHECK(ctx.eval<std::string>(id, jsfn("encode", jsfn("decode", str("[1, 2.5, \"s\", true, {\"k\": []}]")))) ==
        "[1,2.5,\"s\",true,{\"k\":[]}]");
  // a JsonError from the bound function reaches the host as itself
  CHECK(throws([&] { ctx.eval_void(id, jsfn("decode", str("[1,"))); }, "JSON: unexpected end of input"));

  // JSON5 and JSON Lines
  let("d5", jsfn("decode5", str("{y: {z: 3,}, /* c */}")));
  CHECK(ctx.eval<int>(id, fmt(lg.yz, "", "").replace(0, 1, "d5")) == 3);
  CHECK(ctx.eval<std::string>(id, jsfn("encode5", jsfn("decode5", str("{\"b c\": [1, +2, .5, 0x10,]}")))) == "{\"b c\":[1,2,0.5,16]}");  // one key: a Lua table has no order
  ctx.set("jl", std::string("{\"y\": {\"z\": 3}}\n\n[1]\n"));
  let("ls", jsfn("decode_lines", "jl"));
  CHECK(ctx.eval_value(id, "ls").as<std::vector<Value>>().size() == 2);
  CHECK(ctx.eval<std::string>(id, jsfn("encode_lines", "ls")) == "{\"y\":{\"z\":3}}\n[1]\n");
  CHECK(throws([&] { ctx.eval_void(id, jsfn("decode5", str("{a: 01}"))); }, "leading zero"));

  if (!lg.objects) return;
  let("doc5", jsfn("parse5", str("{k: [1, 2,],}")));
  CHECK(ctx.eval<long long>(id, meth(node(meth("doc5", "get", "\"k\"")), "size", "")) == 2);
  let("docl", jsfn("parse_lines", "jl"));
  CHECK(ctx.eval<long long>(id, meth("docl", "size", "")) == 2);
  CHECK(ctx.eval<int>(id, meth("docl", "pointer", "\"/0/y/z\"")) == 3);
  // json.parse: a document read lazily, in the script
  let("doc", jsfn("parse", str("{\"items\": [{\"id\": 1}, {\"id\": 2}], \"name\": \"x\", \"t\": true}")));
  CHECK(ctx.eval<std::string>(id, meth("doc", "type", "")) == "object");
  CHECK(ctx.eval<long long>(id, meth("doc", "size", "")) == 3);
  CHECK(ctx.eval<std::string>(id, meth("doc", "get", "\"name\"")) == "x");
  CHECK(ctx.eval<bool>(id, meth("doc", "get", "\"t\"")));
  CHECK(ctx.eval_value(id, meth("doc", "get", "\"missing\"")).is_nil());
  CHECK(ctx.eval<long long>(id, meth(node(meth("doc", "get", "\"items\"")), "size", "")) == 2);
  CHECK(ctx.eval<int>(id, meth(node(meth(node(meth("doc", "get", "\"items\"")), "get", "1")), "get", "\"id\"")) == 2);
  CHECK(ctx.eval<int>(id, meth("doc", "pointer", "\"/items/0/id\"")) == 1);
  CHECK(ctx.eval<std::vector<std::string>>(id, meth("doc", "keys", "")).size() == 3);
  CHECK(ctx.eval<bool>(id, meth("doc", "has", "\"name\"")) && !ctx.eval<bool>(id, meth("doc", "has", "\"nope\"")));
  CHECK(ctx.eval<std::string>(id, meth(node(meth("doc", "get", "\"items\"")), "encode", "")) == "[{\"id\":1},{\"id\":2}]");
  CHECK(ctx.eval<long long>(id, meth("doc", "memory", "")) > 0);
  Value whole = ctx.eval_value(id, meth("doc", "value", ""));
  CHECK(whole.is_map() && whole.as<std::map<std::string, Value>>()["name"].as<std::string>() == "x");
  CHECK(ctx.eval<std::string>(id, jsfn("encode", "doc")) == "{\"items\":[{\"id\":1},{\"id\":2}],\"name\":\"x\",\"t\":true}");

  // a host document in the script: the same C++ object, not a copy
  Json host = Json::parse(kDoc);
  ctx.set("hdoc", host);
  Value hv = ctx.eval_value(id, "hdoc");
  CHECK(hv.as<Json&>().pointer("/items/2/id").integer() == 3);
  CHECK(ctx.eval<int>(id, meth("hdoc", "pointer", "\"/nested/deep/x/2\"")) == 30);
  Value got = ctx.eval_value(id, meth("hdoc", "get", "\"items\""));
  CHECK(got.as<Json&>().size() == 3);
}

#if defined(TEST_LUA) || defined(TEST_PYTHON) || defined(TEST_RUBY) || defined(TEST_JS) || defined(TEST_AST)
// One document handed from language to language: every one of them gets the same Json object.
static void cross() {
  g_lang = "cross";
  Context ctx;
  ctx.enable_json();
  std::vector<std::pair<const char*, const char*>> ids;  // language, an identity function
#ifdef TEST_LUA
  ids.push_back({"lua", "function(x) return x end"});
#endif
#ifdef TEST_AST
  ids.push_back({"ast", "function(x) return x end"});
#endif
#ifdef TEST_PYTHON
  ids.push_back({"python", "lambda x: x"});
#endif
#ifdef TEST_RUBY
  ids.push_back({"ruby", "lambda { |x| x }"});
#endif
#ifdef TEST_JS
  ids.push_back({"js", "(x) => x"});
#endif
  Value doc = ctx.eval_value(ids[0].first, "json.parse('{\"k\": [1, 2, 3]}')");
  const Json* p = &doc.as<Json&>();
  Value cur = doc;
  for (auto& l : ids) {
    Value f = ctx.eval_value(l.first, l.second);
    cur = f.execute(cur);
    CHECK(&cur.as<Json&>() == p);  // shared, never copied
  }
  // a map made in one language, read in each of the others
  Value m = ctx.eval_value(ids.back().first, std::string(ids.back().first) == "js" ? "({a: 1, b: {c: [2]}})"
                                              : std::string(ids.back().first) == "ruby" ? "{a: 1, b: {c: [2]}}"
                                              : std::string(ids.back().first) == "python" ? "{'a': 1, 'b': {'c': [2]}}"
                                              : "{a = 1, b = {c = {2}}}");
  for (auto& l : ids) {
    Value f = ctx.eval_value(l.first, l.second);
    Value r = f.execute(m);
    CHECK(r.is_map() && r.as<std::map<std::string, Value>>()["b"].as<std::map<std::string, std::vector<int>>>()["c"][0] == 2);
  }
}
#endif

#ifdef TEST_PHP
// PHP: statements over $variables (`return` gives the value), so its checks are written here, not through Lg.
static void php_checks() {
  g_lang = "php";
  Context ctx;
  ctx.enable_json();
  // an associative array is a map, both ways
  Value mv = ctx.eval_value("php", "return ['a' => 1, 'b' => [1, 2], 'c' => ['d' => 'e']];");
  CHECK(mv.is_map() && !mv.is_array());
  auto mm = mv.as<std::map<std::string, Value>>();
  CHECK(mm["a"].as<int>() == 1 && mm["b"].as<std::vector<int>>()[1] == 2 && mm["c"].as<std::map<std::string, std::string>>()["d"] == "e");
  CHECK(ctx.eval_value("php", "return [];").is_array());  // an empty array is a list
  CHECK(ctx.eval_value("php", "return [5 => 'x'];").as<std::map<std::string, std::string>>()["5"] == "x");  // an int key as text
  ctx.set("cfg", std::map<std::string, int>{{"a", 1}, {"b", 2}});
  CHECK(ctx.eval<int>("php", "return $cfg['b'];") == 2);
  // json
  CHECK(ctx.eval<std::string>("php", "return $json->encode(['a' => 1, 'b' => [1, 2.5], 'c' => ['d' => null]]);") ==
        "{\"a\":1,\"b\":[1,2.5],\"c\":{\"d\":null}}");
  CHECK(ctx.eval<int>("php", "$d = $json->decode('{\"y\": {\"z\": 3}}'); return $d['y']['z'];") == 3);
  CHECK(ctx.eval<std::string>("php", "$doc = $json->parse('{\"items\": [{\"id\": 1}, {\"id\": 2}], \"name\": \"x\"}'); return $doc->get('name');") == "x");
  CHECK(ctx.eval<int>("php", "return $doc->get('items')->get(1)->get('id');") == 2);
  CHECK(ctx.eval<int>("php", "return $doc->pointer('/items/0/id');") == 1);
  CHECK(&ctx.eval_value("php", "return $doc;").as<Json&>() == &ctx.eval_value("php", "return $doc;").as<Json&>());  // the same object
  CHECK(throws([&] { ctx.eval_void("php", "$json->decode('[1,');"); }, "JSON: unexpected end of input"));
  // JSON5 and JSON Lines
  CHECK(ctx.eval<int>("php", "$d5 = $json->decode5('{y: {z: 3,},}'); return $d5['y']['z'];") == 3);
  CHECK(ctx.eval<std::string>("php", "return $json->encode5(['a' => [1, 0.5], 'b c' => NAN === 1]);") == "{a:[1,0.5],\"b c\":false}");
  CHECK(ctx.eval<int>("php", "$ls = $json->decode_lines(\"1\\n\\n{\\\"a\\\": 2}\\n\"); return $ls[1]['a'];") == 2);
  CHECK(ctx.eval<std::string>("php", "return $json->encode_lines($ls);") == "1\n{\"a\":2}\n");
  CHECK(ctx.eval<int>("php", "return $json->parse_lines(\"[1]\\n[2, 3]\\n\")->pointer('/1/1');") == 3);
  CHECK(ctx.eval<int>("php", "return $json->parse5('{k: [1, 2,],}')->get('k')->size();") == 2);
}
#endif

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  host_checks();
#ifdef TEST_RUBY
  run({"ruby", "%1 = %2", "{\"a\" => 1, :b => [1, 2], \"c\" => {d: \"e\"}}", "d[\"y\"][\"z\"]", "cfg[\"b\"]", false, false, true});
#endif
#ifdef TEST_LUA
  run({"lua", "%1 = %2", "{a = 1, b = {1, 2}, c = {d = \"e\"}}", "d.y.z", "cfg.b", false, true, true});
#endif
#ifdef TEST_AST
  run({"ast", "%1 = %2", "{a = 1, b = {1, 2}, c = {d = \"e\"}}", "d.y.z", "cfg.b", false, true, true});
#endif
#ifdef TEST_PYTHON
  run({"python", "%1 = %2", "{\"a\": 1, \"b\": [1, 2], \"c\": {\"d\": \"e\"}}", "d[\"y\"][\"z\"]", "cfg[\"b\"]", false, false, true});
#endif
#ifdef TEST_JS
  run({"js", "var %1 = %2", "({a: 1, b: [1, 2], c: {d: \"e\"}})", "d.y.z", "cfg.b", false, false, true});
#endif
#ifdef TEST_GO
  run({"go", "%1 := %2", "map[string]any{\"a\": 1, \"b\": []int{1, 2}, \"c\": map[string]string{\"d\": \"e\"}}",
       "d.(map[string]any)[\"y\"].(map[string]any)[\"z\"]", "cfg[\"b\"]", true, false, true});
#endif
#ifdef TEST_ASTRO
  run({"astro", "%1 = %2", "{a = 1, b = {1, 2}, c = {d = \"e\"}}", "d.y.z", "cfg.b", false, true, false});
#endif
#if defined(TEST_LUA) || defined(TEST_PYTHON) || defined(TEST_RUBY) || defined(TEST_JS) || defined(TEST_AST)
  try {
    cross();
  } catch (const std::exception& e) {
    std::printf("FAIL [cross] exception: %s\n", e.what());
    ++failures;
  }
#endif
#ifdef TEST_PHP
  try {
    php_checks();
  } catch (const std::exception& e) {
    std::printf("FAIL [php] exception: %s\n", e.what());
    ++failures;
  }
#endif
  if (failures) {
    std::printf("%d of %d checks failed\n", failures, checks);
    return 1;
  }
  std::printf("all %d checks passed\n", checks);
  return 0;
}
