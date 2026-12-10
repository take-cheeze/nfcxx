// nfcpoly: protobuf without protoc (nfcpoly::ProtoSchema, ProtoMessage, Context::enable_protobuf: protobuf.add / encode /
// decode / parse / to_json / from_json) from C++ and from every language. The wire bytes are checked against the examples of
// the protobuf encoding documentation. Built by tests/poly/run.sh next to host.cpp with the same TEST_* macros; exit status 0
// when every check passes.
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "nfcpoly.hpp"

using nfcpoly::Context;
using nfcpoly::ProtoMessage;
using nfcpoly::ProtoSchema;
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

static std::string hex(const std::string& s) {
  static const char* d = "0123456789abcdef";
  std::string o;
  for (unsigned char c : s) o += d[c >> 4], o += d[c & 15];
  return o;
}
static std::string unhex(const std::string& h) {
  std::string o;
  for (std::size_t i = 0; i + 1 < h.size(); i += 2) o += static_cast<char>(std::stoi(h.substr(i, 2), nullptr, 16));
  return o;
}

static const char* kProto = R"(
// a comment
syntax = "proto3";
package demo;
option java_package = "x.y"; import "google/protobuf/empty.proto";  /* skipped */

enum Color { RED = 0; GREEN = 1; BLUE = 2; }

message Point {
  sint32 x = 1;
  sint32 y = 2;
}

message Shape {
  string name = 1;
  Color color = 2;
  repeated Point points = 3;
  map<string, int64> tags = 4;
  bytes blob = 5;
  repeated int32 nums = 6;
  optional bool visible = 7;
  oneof extra {
    string note = 8;
    Point center = 9;
  }
  uint64 big = 10;
  double area = 11;
  float ratio = 12;
  reserved 13, 14;
}

service Shapes { rpc Get (Point) returns (Shape); }
)";

// The same Shape, as JSON text and as the proto3 JSON mapping writes it.
static const char* kShapeJson =
    R"({"name": "tri", "color": "BLUE", "points": [{"x": 1, "y": -2}, {"x": 3, "y": 4}], "tags": {"a": 1},)"
    R"( "nums": [1, 2, 300], "visible": false, "area": 2.5})";
static const char* kShapeCanon =
    R"({"name":"tri","color":"BLUE","points":[{"x":1,"y":-2},{"x":3,"y":4}],"tags":{"a":"1"},"nums":[1,2,300],"visible":false,"area":2.5})";

// ---- from C++ ---------------------------------------------------------------------------------------------------------
static void host_checks() {
  g_lang = "host";
  // the examples of https://protobuf.dev/programming-guides/encoding/
  ProtoSchema t;
  t.add("syntax = 'proto3'; message T1 { int32 a = 1; string b = 2; repeated int32 d = 4; sint32 z = 5; sint64 w = 6;"
        " int32 neg = 7; fixed32 f = 8; double g = 9; int64 i64 = 10; uint32 u32 = 11; sfixed64 sf = 12; bool flag = 13;"
        " string foo_bar = 14; }");
  auto enc = [&](const char* json) { return hex(t.from_json("T1", json)); };
  CHECK(enc(R"({"a": 150})") == "089601");
  CHECK(enc(R"({"b": "testing"})") == "120774657374696e67");
  CHECK(enc(R"({"d": [3, 270, 86942]})") == "2206038e029ea705");  // packed: proto3's default
  CHECK(enc(R"({"z": -1, "w": -2})") == "28013003");              // zigzag
  CHECK(enc(R"({"neg": -1})") == "38ffffffffffffffffff01");       // a negative int32 takes ten bytes
  CHECK(enc(R"({"f": 1, "g": 1.5})") == "450100000049000000000000f83f");
  CHECK(enc(R"({"a": 0, "b": "", "d": [], "flag": false})") == "");  // proto3: defaults are not written
  CHECK(enc(R"({"i64": "-5", "u32": 4294967295, "sf": "-1"})") == "50fbffffffffffffffff0158ffffffff0f61ffffffffffffffff");
  CHECK(enc(R"({"fooBar": "x"})") == enc(R"({"foo_bar": "x"})"));  // the JSON name or the field name
  CHECK(t.encode("T1", Value(nfcpoly::detail::Conv<std::map<std::string, int>>::to(nullptr, {{"a", 150}}))) == unhex("089601"));

  Value v = t.decode("T1", unhex("089601" "2206038e029ea705" "28013003" "38ffffffffffffffffff01" "720178"));
  CHECK(v.is_map());
  auto mv = v.as<std::map<std::string, Value>>();
  CHECK(mv["a"].as<int>() == 150 && mv["z"].as<int>() == -1 && mv["w"].as<int>() == -2 && mv["neg"].as<int>() == -1);
  CHECK(mv["d"].as<std::vector<int>>() == std::vector<int>({3, 270, 86942}));
  CHECK(mv["foo_bar"].as<std::string>() == "x" && mv.count("b") == 0);  // absent fields are absent
  CHECK(v.as<std::map<std::string, Value>>().size() == 6);
  // unknown fields (here 15, a varint, and 16, length-delimited, and a group 17) are skipped
  CHECK(t.decode("T1", unhex("7801" "820102abcd" "8b01089601" "8c01" "089601")).as<std::map<std::string, int>>()["a"] == 150);
  CHECK(t.to_json("T1", unhex("089601" "50fbffffffffffffffff01")) == R"({"a":150,"i64":"-5"})");

  // proto2: repeated fields are not packed unless they say so; a field with presence is written even when 0
  ProtoSchema p2;
  p2.add("syntax = \"proto2\"; message R { repeated int32 v = 1; repeated int32 pk = 2 [packed = true]; optional int32 o = 3;"
         " required string r = 4; }");
  CHECK(hex(p2.from_json("R", R"({"v": [1, 2], "pk": [1, 2], "o": 0})")) == "08010802120201021800");
  // a decoder takes either form whatever the declaration
  CHECK(p2.decode("R", unhex("0a020102" "10011002")).as<std::map<std::string, std::vector<int>>>()["v"].size() == 2);
  CHECK(p2.decode("R", unhex("0a020102" "10011002")).as<std::map<std::string, std::vector<int>>>()["pk"][1] == 2);

  // the schema
  ProtoSchema s;
  s.add(kProto);
  CHECK(s.has("demo.Shape") && s.has(".demo.Point") && !s.has("Shape") && !s.has("demo.Color"));
  std::vector<std::string> types = s.types();
  // the imported well-known type, then the file's own, not the map entry
  CHECK(types.size() == 3 && types[0] == "google.protobuf.Empty" && types[1] == "demo.Point" && types[2] == "demo.Shape");

  std::string b = s.from_json("demo.Shape", kShapeJson);
  CHECK(s.to_json("demo.Shape", b) == kShapeCanon);
  CHECK(nfcpoly::json_decode(s.to_json("demo.Shape", b)).is_map());
  Value plain = s.decode("demo.Shape", b);
  CHECK(s.encode("demo.Shape", plain) == b);  // plain values back to the same bytes

  // a lazy message
  ProtoMessage m = s.parse("demo.Shape", b);
  CHECK(m.type() == "demo.Shape" && m.size() == b.size() && m.bytes() == b);
  CHECK(m.get("name").as<std::string>() == "tri" && m.get("color").as<std::string>() == "BLUE");
  CHECK(m.get("big").as<long long>() == 0 && !m.has("big"));  // absent: the default
  CHECK(m.has("visible") && !m.get("visible").as<bool>());   // optional: present although false
  CHECK(m.get("note").is_nil() && !m.has("note"));           // a oneof member: nil when absent
  CHECK(m.get("blob").as<std::string>().empty());
  CHECK(m.get("tags").as<std::map<std::string, long long>>()["a"] == 1);
  CHECK(m.get("nums").as<std::vector<int>>() == std::vector<int>({1, 2, 300}));
  CHECK(m.get("area").as<double>() == 2.5 && m.get("ratio").as<double>() == 0.0);
  auto pts = m.get("points").as<std::vector<std::map<std::string, int>>>();
  CHECK(pts.size() == 2 && pts[0]["y"] == -2 && pts[1]["x"] == 3);
  CHECK(!m.message("center").has_value());
  CHECK(m.keys() == std::vector<std::string>({"name", "color", "points", "tags", "nums", "visible", "area"}));
  CHECK(m.json() == kShapeCanon);
  CHECK(throws([&] { m.get("nope"); }, "demo.Shape has no field nope"));
  CHECK(throws([&] { m.message("name"); }, "is not a message field"));

  // a submessage is a view into the same bytes; a message is a field value
  ProtoMessage c = s.parse("demo.Shape", s.from_json("demo.Shape", R"({"center": {"x": 5, "y": 6}})"));
  std::optional<ProtoMessage> center = c.message("center");
  CHECK(center && center->type() == "demo.Point" && center->get("x").as<int>() == 5 && center->size() == 4);
  CHECK(center->bytes() == unhex("080a100c"));
  std::map<std::string, Value> with;
  with.emplace("name", Value(nfcpoly::detail::Var::string("w")));
  with.emplace("center", Value(nfcpoly::detail::Var::map({"x"}, {nfcpoly::detail::Var::integer(5)})));
  CHECK(s.decode("demo.Shape", s.encode("demo.Shape", Value(nfcpoly::detail::Conv<std::map<std::string, Value>>::to(nullptr, with))))
            .as<std::map<std::string, Value>>()["center"].as<std::map<std::string, int>>()["x"] == 5);

  // 64 bits, floats, bytes, enums by number
  std::string big = s.from_json("demo.Shape", R"({"big": "18446744073709551615", "ratio": 0.1, "blob": "AAEC/w==", "color": 2})");
  CHECK(s.to_json("demo.Shape", big) == R"({"color":"BLUE","blob":"AAEC/w==","big":"18446744073709551615","ratio":0.1})");
  auto bm = s.decode("demo.Shape", big).as<std::map<std::string, Value>>();
  CHECK(bm["big"].as<long long>() == -1);  // the bits of a uint64 past int64
  CHECK(bm["ratio"].as<double>() == 0.1);  // a float reads as its shortest decimal
  CHECK(bm["blob"].as<std::string>() == std::string("\0\1\2\xff", 4));
  CHECK(s.decode("demo.Shape", unhex("1007")).as<std::map<std::string, Value>>()["color"].as<int>() == 7);  // not in the enum

  // types resolve as protoc resolves them, and when they are used: files in any order
  ProtoSchema o;
  o.add("message A { B b = 1; }");
  o.add("message B { int32 x = 1; }");
  CHECK(hex(o.from_json("A", R"({"b": {"x": 1}})")) == "0a020801");
  ProtoSchema n;
  n.add("package p; message Outer { message Inner { int32 v = 1; } Inner i = 1; } message Other { Outer.Inner j = 1; .p.Outer k = 2; }");
  CHECK(hex(n.from_json("p.Other", R"({"j": {"v": 2}})")) == "0a020802");
  CHECK(n.has("p.Outer.Inner"));
  ProtoSchema mk;
  mk.add("message M { map<int32, string> m = 1; map<bool, Inner> b = 2; message Inner { string s = 1; } }");
  CHECK(hex(mk.from_json("M", R"({"m": {"7": "x"}})")) == "0a050807120178");
  CHECK(mk.decode("M", unhex("0a050807120178")).as<std::map<std::string, std::map<std::string, std::string>>>()["m"]["7"] == "x");
  CHECK(mk.to_json("M", mk.from_json("M", R"({"b": {"true": {"s": "y"}}})")) == R"({"b":{"true":{"s":"y"}}})");

  // oneof: one member at a time. Encoding two is an error; on the wire, the last member read clears the others.
  CHECK(throws([&] { s.from_json("demo.Shape", R"({"center": {"x": 5}, "note": "n"})"); }, "demo.Shape: oneof extra has both note and center"));
  CHECK(hex(s.from_json("demo.Shape", R"({"center": null, "note": "n"})")) == "42016e");  // null is not set
  std::string both = unhex("420178" "4a04080a100c");  // note, then center
  CHECK(s.decode("demo.Shape", both).as<std::map<std::string, Value>>().count("note") == 0);
  ProtoMessage bm2 = s.parse("demo.Shape", both);
  CHECK(bm2.get("note").is_nil() && !bm2.has("note") && bm2.has("center") && bm2.message("center")->get("x").as<int>() == 5);
  CHECK(s.parse("demo.Shape", unhex("4a04080a100c" "420178")).get("note").as<std::string>() == "x");
  CHECK(!s.parse("demo.Shape", unhex("4a04080a100c" "420178")).message("center").has_value());

  // a message field that occurs twice is the merge of the two
  std::string twice = unhex("4a020802" "4a021004");  // center {x: 1}, then center {y: 2}
  auto merged = s.decode("demo.Shape", twice).as<std::map<std::string, std::map<std::string, int>>>()["center"];
  CHECK(merged["x"] == 1 && merged["y"] == 2);
  std::optional<ProtoMessage> mc = s.parse("demo.Shape", twice).message("center");
  CHECK(mc && mc->get("x").as<int>() == 1 && mc->get("y").as<int>() == 2 && mc->bytes() == unhex("08021004"));
  CHECK(s.to_json("demo.Shape", twice) == R"({"center":{"x":1,"y":2}})");

  // proto2 [default = ...]: what an absent field reads as
  ProtoSchema d2;
  d2.add("syntax = 'proto2'; enum E { A = 1; B = 2; } message D { optional int32 i = 1 [default = 7];"
         " optional string s = 2 [default = \"a\\nb\\x41\\101\"]; optional E e = 3 [default = B]; optional double d = 4 [default = -inf];"
         " optional bool b = 5 [default = true]; optional uint64 u = 6 [default = 0xffffffffffffffff]; optional int32 n = 7; }");
  ProtoMessage dm = d2.parse("D", "");
  CHECK(dm.get("i").as<int>() == 7 && dm.get("s").as<std::string>() == "a\nbAA" && dm.get("e").as<std::string>() == "B");
  CHECK(std::isinf(dm.get("d").as<double>()) && dm.get("d").as<double>() < 0 && dm.get("b").as<bool>());
  CHECK(dm.get("u").as<long long>() == -1 && dm.get("n").is_nil() && !dm.has("i"));
  CHECK(d2.parse("D", unhex("0803")).get("i").as<int>() == 3);
  CHECK(d2.decode("D", "").as<std::map<std::string, Value>>().empty());  // decode gives what is on the wire

  // the well-known types: built in for their imports, with their JSON forms
  ProtoSchema wk;
  wk.add(R"(syntax = "proto3"; package wk; import "google/protobuf/timestamp.proto"; import "google/protobuf/duration.proto"; import "google/protobuf/wrappers.proto"; import "google/protobuf/struct.proto"; import "google/protobuf/field_mask.proto"; import "google/protobuf/any.proto"; import "google/protobuf/empty.proto";
    message P { int32 x = 1; }
    message W { google.protobuf.Timestamp ts = 1; google.protobuf.Duration du = 2; google.protobuf.Int64Value i = 3;
      google.protobuf.StringValue s = 4; google.protobuf.Struct st = 5; google.protobuf.Value v = 6; google.protobuf.ListValue l = 7;
      google.protobuf.FieldMask fm = 8; google.protobuf.Any any = 9; google.protobuf.Empty e = 10; google.protobuf.BoolValue b = 11;
      repeated google.protobuf.Any anys = 12; double plain = 13; })");
  CHECK(wk.has("google.protobuf.Timestamp") && wk.has("google.protobuf.ListValue") && wk.has("google.protobuf.BytesValue"));
  wk.add("import 'google/protobuf/struct.proto';");  // a second import adds nothing
  const char* wj =
      R"({"ts": "1972-01-01T10:00:20.021Z", "du": "-1.5s", "i": "5", "s": "x", "st": {"a": 1, "b": [true, null, "s"], "c": {"d": {}}},)"
      R"( "v": [1, "two"], "l": [], "fm": "fooBar,a.bC", "any": {"@type": "type.googleapis.com/wk.P", "x": 1}, "e": {}, "b": false,)"
      R"( "anys": [{"@type": "type.googleapis.com/google.protobuf.Duration", "value": "2s"}], "plain": 3.0})";
  std::string wb = wk.from_json("wk.W", wj);
  CHECK(wk.to_json("wk.W", wb) ==
        R"({"ts":"1972-01-01T10:00:20.021Z","du":"-1.500s","i":"5","s":"x","st":{"a":1,"b":[true,null,"s"],"c":{"d":{}}},)"
        R"("v":[1,"two"],"l":[],"fm":"fooBar,a.bC","any":{"@type":"type.googleapis.com/wk.P","x":1},"e":{},"b":false,)"
        R"("anys":[{"@type":"type.googleapis.com/google.protobuf.Duration","value":"2s"}],"plain":3})");
  auto wm = wk.decode("wk.W", wb).as<std::map<std::string, Value>>();  // plain values keep the messages' own fields
  CHECK(wm["ts"].as<std::map<std::string, long long>>()["seconds"] == 63108020 && wm["ts"].as<std::map<std::string, long long>>()["nanos"] == 21000000);
  CHECK(wm["du"].as<std::map<std::string, long long>>()["nanos"] == -500000000);
  CHECK(wk.to_json("google.protobuf.Timestamp", wk.from_json("google.protobuf.Timestamp", R"("1972-01-01T10:00:20.021+01:00")")) ==
        R"("1972-01-01T09:00:20.021Z")");
  CHECK(wk.to_json("google.protobuf.Timestamp", wk.from_json("google.protobuf.Timestamp", R"("0001-01-01T00:00:00Z")")) == R"("0001-01-01T00:00:00Z")");
  CHECK(wk.to_json("google.protobuf.Timestamp", wk.from_json("google.protobuf.Timestamp", R"("1969-12-31T23:59:59.000000001Z")")) ==
        R"("1969-12-31T23:59:59.000000001Z")");
  CHECK(wk.to_json("google.protobuf.Duration", wk.from_json("google.protobuf.Duration", R"("0.000010s")")) == R"("0.000010s")");
  CHECK(wk.to_json("google.protobuf.Value", wk.from_json("google.protobuf.Value", "null")) == "null");
  CHECK(throws([&] { wk.from_json("wk.W", R"({"ts": "1972-01-01 10:00:20Z"})"); }, "bad Timestamp"));
  CHECK(throws([&] { wk.from_json("wk.W", R"({"ts": "10000-01-01T00:00:00Z"})"); }, "bad Timestamp"));
  CHECK(throws([&] { wk.from_json("wk.W", R"({"du": "1.5"})"); }, "bad Duration"));
  CHECK(throws([&] { wk.from_json("wk.W", R"({"st": [1]})"); }, "Struct is a JSON object"));
  CHECK(throws([&] { wk.from_json("wk.W", R"({"any": {"@type": "x/wk.Nope"}})"); }, "unknown message type wk.Nope"));

  // a schema is a handle: a copy sees the types added later, and so does a message already parsed
  ProtoSchema alias = o;
  o.add("message C { A a = 1; }");
  CHECK(alias.has("C"));

  // errors
  CHECK(throws([] { ProtoSchema().add("message X { int32 a = 1 }"); }, "expected ';', got '}' at line 1"));
  CHECK(throws([] { ProtoSchema().add("syntax = \"proto3\";\nmessage X {\n  int32 a = 1;\n  int32 b = 1;\n}"); }, "used twice in X at line 4"));
  CHECK(throws([] { ProtoSchema().add("message X { repeated group G = 1 { } }"); }, "groups are not supported"));
  CHECK(throws([] { ProtoSchema().add("message X { map<double, int32> m = 1; }"); }, "bad map key type double"));
  CHECK(throws([] { ProtoSchema().add("message X {} message X {}"); }, "duplicate type X"));
  CHECK(throws([] { ProtoSchema().add("message X { int32 a = 0; }"); }, "out of range"));
  ProtoSchema half;
  CHECK(throws([&] { half.add("message Good { int32 a = 1; } message Bad {"); }, "unexpected end"));
  CHECK(!half.has("Good"));  // a file that does not parse adds nothing
  ProtoSchema lazy;
  lazy.add("message Y { Nope n = 1; }");
  CHECK(throws([&] { lazy.from_json("Y", R"({"n": {}})"); }, "unknown type Nope (field Y.n)"));
  CHECK(throws([&] { s.from_json("demo.Shape", R"({"nope": 1})"); }, "demo.Shape has no field nope"));
  CHECK(throws([&] { t.from_json("T1", R"({"a": 4294967296})"); }, "out of range"));
  CHECK(throws([&] { t.from_json("T1", R"({"a": "x"})"); }, "T1.a: expected an integer, got string"));
  CHECK(throws([&] { t.from_json("T1", R"({"b": 1})"); }, "expected a string, got integer"));
  CHECK(throws([&] { t.from_json("T1", R"({"d": 1})"); }, "expected an array"));
  CHECK(throws([&] { s.from_json("demo.Shape", R"({"color": "PURPLE"})"); }, "no value PURPLE in enum demo.Color"));
  CHECK(throws([&] { s.from_json("demo.Nope", "{}"); }, "unknown message type demo.Nope"));
  CHECK(throws([&] { t.decode("T1", unhex("08")); }, "malformed wire bytes"));
  CHECK(throws([&] { t.decode("T1", unhex("1205ab")); }, "malformed wire bytes"));
  CHECK(throws([&] { s.parse("demo.Shape", unhex("1a05")); }, "malformed wire bytes"));  // checked when parsed
  CHECK(throws([&] { s.encode("demo.Shape", Value(nfcpoly::detail::Var::integer(3))); }, "expected a map for demo.Shape"));
}

// ---- every language -----------------------------------------------------------------------------------------------------
struct Lg {
  const char* id;
  const char* let;    // how a snippet defines a global: %1 = %2
  const char* shape;  // the Shape of kShapeJson as a script value
  const char* ping;   // {"n": 150}
  const char* fld;    // a field of a decoded map: %1 the map, %2 the name
  bool go;            // capitalized names
  bool colon;         // Lua: m:get(...)
  bool objects;       // ProtoMessage objects can cross into the language (not astro)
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
  ProtoSchema schema;
  schema.add(kProto);
  Context ctx;
  ctx.enable_protobuf(schema);
  ctx.enable_protobuf();  // twice is fine: the first schema stays
  const char* id = lg.id;
  auto m = [&](const std::string& name) {  // Go: to_json -> ToJson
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
  auto str = [&](const std::string& s) { return lg.go ? "`" + s + "`" : "'" + s + "'"; };
  auto pb = [&](const std::string& f, const std::string& args) { return "protobuf." + m(f) + "(" + args + ")"; };
  auto meth = [&](const std::string& obj, const std::string& f, const std::string& args) {
    return obj + (lg.colon ? ":" : ".") + m(f) + "(" + args + ")";
  };
  auto let = [&](const std::string& name, const std::string& expr) { ctx.eval_void(id, fmt(lg.let, name, expr)); };
  auto bytes = [&](const std::string& expr) {  // wire bytes from a script (JavaScript: a string or a Uint8Array)
    if (std::string(id) != "js") return ctx.eval<std::string>(id, expr);
    Value v = ctx.eval_value(id, "(x => typeof x === 'string' ? x : Array.from(x))(" + expr + ")");
    if (!v.is_array()) return v.as<std::string>();
    std::string out;
    for (int c : v.as<std::vector<int>>()) out += static_cast<char>(c);
    return out;
  };
  const std::string shape_t = str("demo.Shape");
  const std::string expect = schema.from_json("demo.Shape", kShapeJson);

  // a script value to wire bytes: the same bytes as the host makes
  CHECK(bytes(pb("encode", shape_t + ", " + lg.shape)) == expect);
  CHECK(ctx.eval<bool>(id, pb("has", shape_t)) && !ctx.eval<bool>(id, pb("has", str("demo.Nope"))));
  CHECK(ctx.eval<std::vector<std::string>>(id, pb("types", "")).size() == 3);

  // wire bytes from the host, decoded in the script
  ctx.set("hb", expect);
  let("s", pb("decode", shape_t + ", hb"));
  CHECK(ctx.eval<std::string>(id, fmt(lg.fld, "s", "name")) == "tri");
  CHECK(ctx.eval<std::string>(id, fmt(lg.fld, "s", "color")) == "BLUE");
  Value sv = ctx.eval_value(id, "s");
  CHECK(sv.is_map());
  auto sm = sv.as<std::map<std::string, Value>>();
  CHECK(sm["points"].as<std::vector<std::map<std::string, int>>>()[0]["y"] == -2);
  CHECK(sm["nums"].as<std::vector<int>>()[2] == 300 && sm["area"].as<double>() == 2.5);
  // ... and encoded again, from the script's own value
  CHECK(bytes(pb("encode", shape_t + ", s")) == expect);
  CHECK(ctx.eval<std::string>(id, pb("to_json", shape_t + ", hb")) == kShapeCanon);
  CHECK(bytes(pb("from_json", shape_t + ", " + str(kShapeJson))) == expect);

  // the script's own bytes back into the module (Python: bytes; JavaScript: a Uint8Array, since they are not UTF-8 text)
  CHECK(ctx.eval<std::string>(id, pb("to_json", shape_t + ", " + pb("encode", shape_t + ", " + lg.shape))) == kShapeCanon);
  if (std::string(id) == "js") {
    CHECK(ctx.eval<std::string>(id, "protobuf.encode('demo.Shape', " + std::string(lg.shape) + ").constructor.name") == "Uint8Array");
    CHECK(bytes("protobuf.encode('demo.Shape', {blob: new Uint8Array([0, 1, 2, 255])})") ==
          schema.from_json("demo.Shape", R"({"blob": "AAEC/w=="})"));
    CHECK(throws([&] { ctx.eval_void(id, "protobuf.decode('demo.Shape', [1, 2])"); }, "expected wire bytes (a string), got Array"));
  }
  if (std::string(id) == "python")
    CHECK(ctx.eval<std::string>(id, "type(protobuf.encode('demo.Shape', " + std::string(lg.shape) + ")).__name__") == "bytes");

  // types declared by the script are the host's too (the schema is shared)
  ctx.eval_void(id, pb("add", str("message Ping { int32 n = 1; }")));
  CHECK(schema.has("Ping"));
  CHECK(bytes(pb("encode", str("Ping") + ", " + lg.ping)) == std::string("\x08\x96\x01"));

  // errors reach the host as themselves
  CHECK(throws([&] { ctx.eval_void(id, pb("encode", str("Ping") + ", " + pb("decode", shape_t + ", hb"))); }, "Ping has no field"));
  CHECK(throws([&] { ctx.eval_void(id, pb("add", str("message {"))); }, "expected a name"));

  if (!lg.objects) return;
  // a lazy message in the script
  let("pm", pb("parse", shape_t + ", hb"));
  CHECK(ctx.eval<std::string>(id, meth("pm", "type", "")) == "demo.Shape");
  CHECK(ctx.eval<std::string>(id, meth("pm", "get", "\"name\"")) == "tri");
  CHECK(ctx.eval<long long>(id, meth("pm", "get", "\"big\"")) == 0);
  CHECK(!ctx.eval<bool>(id, meth("pm", "has", "\"big\"")) && ctx.eval<bool>(id, meth("pm", "has", "\"visible\"")));
  CHECK(ctx.eval_value(id, meth("pm", "get", "\"note\"")).is_nil());
  CHECK(ctx.eval<std::vector<std::string>>(id, meth("pm", "keys", "")).size() == 7);
  CHECK(ctx.eval<std::string>(id, meth("pm", "json", "")) == kShapeCanon);
  CHECK(bytes(meth("pm", "bytes", "")) == expect);
  CHECK(ctx.eval<long long>(id, meth("pm", "size", "")) == static_cast<long long>(expect.size()));
  // a repeated message field: ProtoMessage objects over the same bytes
  auto pts = ctx.eval<std::vector<Value>>(id, meth("pm", "get", "\"points\""));
  CHECK(pts.size() == 2 && pts[1].as<ProtoMessage&>().get("y").as<int>() == 4);
  CHECK(pts[0].as<ProtoMessage&>().type() == "demo.Point");
  // a ProtoMessage is a field value, and a message value, of the encoder
  let("pt", pb("parse", str("demo.Point") + ", " + pb("encode", str("demo.Point") + ", " + pb("decode", str("demo.Point") + ", " +
                                                                                          pb("from_json", str("demo.Point") + ", " + str("{\"x\": 9}"))))));
  CHECK(bytes(pb("encode", str("demo.Point") + ", pt")) == std::string("\x08\x12"));
  CHECK(throws([&] { ctx.eval_void(id, pb("encode", shape_t + ", pt")); }, "a demo.Point where demo.Shape is expected"));

  // a host message in the script: the same object
  ProtoMessage hm = schema.parse("demo.Shape", expect);
  ctx.set("hm", hm);
  CHECK(ctx.eval<std::string>(id, meth("hm", "get", "\"color\"")) == "BLUE");
  Value back = ctx.eval_value(id, "hm");
  CHECK(back.as<ProtoMessage&>().bytes() == expect);
}

#ifdef TEST_PHP
// PHP: statements over $variables (`return` gives the value), so its checks are written here, not through Lg.
static void php_checks() {
  g_lang = "php";
  ProtoSchema schema;
  schema.add(kProto);
  Context ctx;
  ctx.enable_protobuf(schema);
  const std::string expect = schema.from_json("demo.Shape", kShapeJson);
  const char* shape =
      "['name' => 'tri', 'color' => 'BLUE', 'points' => [['x' => 1, 'y' => -2], ['x' => 3, 'y' => 4]], 'tags' => ['a' => 1],"
      " 'nums' => [1, 2, 300], 'visible' => false, 'area' => 2.5]";
  CHECK(ctx.eval<std::string>("php", "return $protobuf->encode('demo.Shape', " + std::string(shape) + ");") == expect);
  ctx.set("hb", expect);
  CHECK(ctx.eval<std::string>("php", "$s = $protobuf->decode('demo.Shape', $hb); return $s['color'];") == "BLUE");
  CHECK(ctx.eval<int>("php", "return $s['points'][0]['y'];") == -2);
  CHECK(ctx.eval<std::string>("php", "return $protobuf->encode('demo.Shape', $s);") == expect);
  CHECK(ctx.eval<std::string>("php", "return $protobuf->to_json('demo.Shape', $hb);") == kShapeCanon);
  CHECK(ctx.eval<std::string>("php", "$m = $protobuf->parse('demo.Shape', $hb); return $m->get('name');") == "tri");
  CHECK(ctx.eval<int>("php", "return $m->get('points')[1]->get('y');") == 4);
  CHECK(!ctx.eval<bool>("php", "return $m->has('big');") && ctx.eval<long long>("php", "return $m->get('big');") == 0);
  ctx.eval_void("php", "$protobuf->add('message Ping { int32 n = 1; }');");
  CHECK(schema.has("Ping") && ctx.eval<std::string>("php", "return $protobuf->encode('Ping', ['n' => 150]);") == std::string("\x08\x96\x01"));
  CHECK(throws([&] { ctx.eval_void("php", "$protobuf->encode('Ping', ['m' => 1]);"); }, "Ping has no field m"));
}
#endif

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  host_checks();
#ifdef TEST_RUBY
  run({"ruby", "%1 = %2",
       "{\"name\" => \"tri\", \"color\" => \"BLUE\", \"points\" => [{\"x\" => 1, \"y\" => -2}, {x: 3, y: 4}], \"tags\" => {\"a\" => 1},"
       " \"nums\" => [1, 2, 300], \"visible\" => false, \"area\" => 2.5}",
       "{n: 150}", "%1[\"%2\"]", false, false, true});
#endif
#ifdef TEST_LUA
  run({"lua", "%1 = %2",
       "{name = \"tri\", color = \"BLUE\", points = {{x = 1, y = -2}, {x = 3, y = 4}}, tags = {a = 1}, nums = {1, 2, 300},"
       " visible = false, area = 2.5}",
       "{n = 150}", "%1.%2", false, true, true});
#endif
#ifdef TEST_AST
  run({"ast", "%1 = %2",
       "{name = \"tri\", color = \"BLUE\", points = {{x = 1, y = -2}, {x = 3, y = 4}}, tags = {a = 1}, nums = {1, 2, 300},"
       " visible = false, area = 2.5}",
       "{n = 150}", "%1.%2", false, true, true});
#endif
#ifdef TEST_PYTHON
  run({"python", "%1 = %2",
       "{'name': 'tri', 'color': 'BLUE', 'points': [{'x': 1, 'y': -2}, {'x': 3, 'y': 4}], 'tags': {'a': 1}, 'nums': [1, 2, 300],"
       " 'visible': False, 'area': 2.5}",
       "{'n': 150}", "%1[\"%2\"]", false, false, true});
#endif
#ifdef TEST_JS
  run({"js", "var %1 = %2",
       "({name: 'tri', color: 'BLUE', points: [{x: 1, y: -2}, {x: 3, y: 4}], tags: {a: 1}, nums: [1, 2, 300], visible: false,"
       " area: 2.5})",
       "({n: 150})", "%1.%2", false, false, true});
#endif
#ifdef TEST_GO
  run({"go", "%1 := %2",
       "map[string]any{\"name\": \"tri\", \"color\": \"BLUE\", \"points\": []any{map[string]any{\"x\": 1, \"y\": -2},"
       " map[string]any{\"x\": 3, \"y\": 4}}, \"tags\": map[string]any{\"a\": 1}, \"nums\": []int{1, 2, 300}, \"visible\": false,"
       " \"area\": 2.5}",
       "map[string]any{\"n\": 150}", "%1.(map[string]any)[\"%2\"]", true, false, true});
#endif
#ifdef TEST_ASTRO
  run({"astro", "%1 = %2",
       "{name = \"tri\", color = \"BLUE\", points = {{x = 1, y = -2}, {x = 3, y = 4}}, tags = {a = 1}, nums = {1, 2, 300},"
       " visible = false, area = 2.5}",
       "{n = 150}", "%1.%2", false, true, false});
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
