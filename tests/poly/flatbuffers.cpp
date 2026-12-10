// nfcpoly: FlatBuffers without flatc (nfcpoly::FlatSchema, FlatTable, Context::enable_flatbuffers: flatbuffers.add / encode
// / decode / parse / to_json / from_json) from C++ and from every language. A buffer flatc 2.0.8 built from kMonsterJson is
// embedded as kFlatcMonster: decoding it must give flatc's own JSON of it. Built by tests/poly/run.sh next to host.cpp with
// the same TEST_* macros; exit status 0 when every check passes.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "nfcpoly.hpp"

using nfcpoly::Context;
using nfcpoly::FlatSchema;
using nfcpoly::FlatTable;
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
static std::uint32_t u32(const std::string& b, std::size_t at) {
  std::uint32_t v;
  std::memcpy(&v, b.data() + at, 4);
  return v;
}

static const char* kSchema = R"(
// test schema
namespace game.sample;
include "other.fbs";  // read and skipped
attribute "priority";

enum Color : byte { Red = 0, Green, Blue = 2 }
enum Flags : ubyte (bit_flags) { Fly, Swim, Run }

struct Vec3 { x: float; y: float; z: float; }
struct Pair (force_align: 8) { a: short; b: Vec3; c: [int:3]; }

table Weapon { name: string; damage: short = 3; }
table Note { text: string (priority: 1); }

union Equipment { Weapon, Note }

table Monster {
  pos: Vec3;
  mana: short = 150;
  hp: short = 100;
  name: string (required);
  friendly: bool = false (deprecated);
  inventory: [ubyte];
  color: Color = Blue;
  weapons: [Weapon];
  equipped: Equipment;
  path: [Vec3];
  tags: [string];
  flags: Flags;
  big: ulong;
  ratio: double = 0.5;
  maybe: int = null;
  pair: Pair;
  child: Monster;
}

rpc_service Arena { Fight(Monster): Monster; }

root_type Monster;
file_identifier "MONS";
)";

// JSON5, as flatc's own parser takes it
static const char* kMonsterJson = R"({
  pos: {x: 1, y: 2, z: 3},
  mana: 150,
  hp: 300,
  name: "Orc",
  inventory: [0, 1, 2, 255],
  color: "Red",
  weapons: [{name: "Sword", damage: 3}, {name: "Axe", damage: 5}],
  equipped_type: "Weapon",
  equipped: {name: "Bow", damage: 7},
  path: [{x: 1, y: 2, z: 3}, {x: 4, y: 5, z: 6}],
  tags: ["a", "", "ccc"],
  flags: "Fly Run",
  big: 9007199254740993,
  ratio: 0.25,
  maybe: 0,
  pair: {a: -2, b: {x: 0.5, y: 0, z: -1}, c: [7, 8, 9]},
  child: {name: "Kid", hp: 1, equipped_type: "Note", equipped: {text: "hi"}},
})";

// `flatc -b` of kSchema and kMonsterJson
static const char* kFlatcMonster =
    "340000004d4f4e530000000028006c000c0000000a00180000001c00070020000800240028002c0009005c00640030003400580028000000"
    "0000000001052c010000803f00000040000040403c01000030010000e8000000d0000000b00000008400000000000000feff00000000003f"
    "00000000000080bf07000000080000000900000000000000000000002c0000000100000000002000000000000000d03f1800100000000000"
    "06000800000000000000000005000c001800000000020100180000000400000062ffffff040000000200000068690000030000004b696400"
    "00000000030000001c0000001000000004000000030000006363630000000000000000000100000061000000020000000000803f00000040"
    "00004040000080400000a0400000c040e0ffffff000007000400000003000000426f7700020000002c0000000c00000008000c0008000600"
    "0800000000000500040000000300000041786500000006000800040006000000040000000500000053776f726400000004000000000102ff"
    "030000004f726300";

// `flatc --json --strict-json` of kFlatcMonster, on one line: the defaults left out, enums by name
static const char* kMonsterCanon =
    R"({"pos":{"x":1.0,"y":2.0,"z":3.0},"hp":300,"name":"Orc","inventory":[0,1,2,255],"color":"Red",)"
    R"("weapons":[{"name":"Sword"},{"name":"Axe","damage":5}],"equipped_type":"Weapon","equipped":{"name":"Bow","damage":7},)"
    R"("path":[{"x":1.0,"y":2.0,"z":3.0},{"x":4.0,"y":5.0,"z":6.0}],"tags":["a","","ccc"],"flags":"Fly Run",)"
    R"("big":9007199254740993,"ratio":0.25,"maybe":0,"pair":{"a":-2,"b":{"x":0.5,"y":0.0,"z":-1.0},"c":[7,8,9]},)"
    R"("child":{"hp":1,"name":"Kid","equipped_type":"Note","equipped":{"text":"hi"}}})";

// the value every language builds, and its JSON
static const char* kSmallJson =
    R"({"name": "Orc", "hp": 300, "pos": {"x": 1, "y": 2, "z": 3}, "tags": ["a", "b"], "inventory": [1, 2],)"
    R"( "weapons": [{"name": "Axe", "damage": 5}], "equipped_type": "Weapon", "equipped": {"name": "Bow"}, "color": "Red"})";
static const char* kSmallCanon =
    R"({"pos":{"x":1.0,"y":2.0,"z":3.0},"hp":300,"name":"Orc","inventory":[1,2],"color":"Red",)"
    R"("weapons":[{"name":"Axe","damage":5}],"equipped_type":"Weapon","equipped":{"name":"Bow"},"tags":["a","b"]})";

// ---- from C++ ---------------------------------------------------------------------------------------------------------
static void host_checks() {
  g_lang = "host";
  FlatSchema s;
  s.add(kSchema);
  CHECK(s.root_type() == "game.sample.Monster");
  CHECK(s.has("game.sample.Monster") && s.has("game.sample.Vec3") && !s.has("Monster") && !s.has("game.sample.Color"));
  CHECK(s.types() == std::vector<std::string>({"game.sample.Vec3", "game.sample.Pair", "game.sample.Weapon", "game.sample.Note",
                                               "game.sample.Monster"}));

  // flatc's buffer, read
  const std::string gold = unhex(kFlatcMonster);
  CHECK(s.identifier(gold) == "MONS");
  CHECK(s.to_json("", gold) == kMonsterCanon);
  CHECK(s.to_json("game.sample.Monster", gold) == kMonsterCanon);

  // a buffer built here: flatc's layout rules (the root offset, the identifier, every table's vtable before it), and the
  // same JSON back
  std::string mine = s.from_json("", kMonsterJson);
  CHECK(mine.substr(4, 4) == "MONS" && u32(mine, 0) % 4 == 0 && u32(mine, 0) < mine.size());
  CHECK(s.to_json("", mine) == kMonsterCanon);
  CHECK(mine.size() <= gold.size());  // vtables are shared as flatc shares them
  Value plain = s.decode("", gold);
  CHECK(plain.is_map());
  CHECK(s.to_json("", s.encode("", plain)) == kMonsterCanon);  // plain values back to a buffer
  CHECK(s.encode("", plain) == mine);                          // the same bytes whatever the source

  // the plain values
  auto pm = plain.as<std::map<std::string, Value>>();
  CHECK(pm["name"].as<std::string>() == "Orc" && pm["hp"].as<int>() == 300 && pm.count("mana") == 0);  // a default is left out
  CHECK(pm["color"].as<std::string>() == "Red" && pm["flags"].as<std::string>() == "Fly Run");
  CHECK(pm["inventory"].as<std::vector<int>>() == std::vector<int>({0, 1, 2, 255}));
  CHECK(pm["big"].as<long long>() == 9007199254740993LL && pm["ratio"].as<double>() == 0.25);
  CHECK(pm["pos"].as<std::map<std::string, double>>()["z"] == 3.0);
  CHECK(pm["pair"].as<std::map<std::string, Value>>()["c"].as<std::vector<int>>() == std::vector<int>({7, 8, 9}));
  CHECK(pm["equipped_type"].as<std::string>() == "Weapon" && pm["equipped"].as<std::map<std::string, Value>>()["damage"].as<int>() == 7);
  CHECK(pm["tags"].as<std::vector<std::string>>() == std::vector<std::string>({"a", "", "ccc"}));

  // a table read in place
  FlatTable t = s.parse("", gold);
  CHECK(t.type() == "game.sample.Monster" && t.is_root() && t.size() == gold.size() && t.bytes() == gold);
  CHECK(t.get("name").as<std::string>() == "Orc" && t.get("hp").as<int>() == 300);
  CHECK(!t.has("mana") && t.get("mana").as<int>() == 150);    // absent: the default
  CHECK(t.has("maybe") && t.get("maybe").as<int>() == 0);     // optional: set although 0
  CHECK(s.parse("", s.from_json("", R"({name: "x"})")).get("maybe").is_nil());  // ... and nil when unset
  CHECK(t.get("color").as<std::string>() == "Red");
  CHECK(s.parse("", s.from_json("", R"({name: "x"})")).get("color").as<std::string>() == "Blue");  // a default by name
  CHECK(t.get("friendly").as<bool>() == false && !t.has("friendly"));  // deprecated: never written, reads as its default
  CHECK(t.keys() == std::vector<std::string>({"pos", "hp", "name", "inventory", "color", "weapons", "equipped_type", "equipped",
                                              "path", "tags", "flags", "big", "ratio", "maybe", "pair", "child"}));
  CHECK(t.json() == kMonsterCanon);
  std::optional<FlatTable> child = t.table("child");
  CHECK(child && !child->is_root() && child->type() == "game.sample.Monster" && child->get("name").as<std::string>() == "Kid");
  std::optional<FlatTable> note = child->table("equipped");
  CHECK(note && note->type() == "game.sample.Note" && note->get("text").as<std::string>() == "hi");
  CHECK(!child->table("child").has_value() && child->get("child").is_nil());
  CHECK(t.table("equipped")->get("damage").as<int>() == 7);
  // a table that is not the root: its bytes are its own buffer
  CHECK(s.to_json("game.sample.Monster", child->bytes()) == R"({"hp":1,"name":"Kid","equipped_type":"Note","equipped":{"text":"hi"}})");
  CHECK(s.to_json("game.sample.Note", note->bytes()) == R"({"text":"hi"})");
  CHECK(s.identifier(child->bytes()) == "MONS");  // the root type: with the file_identifier
  CHECK(throws([&] { t.get("nope"); }, "Monster has no field nope"));
  CHECK(throws([&] { t.table("name"); }, "is no table"));
  CHECK(throws([] { FlatTable().get("x"); }, "an empty FlatTable"));

  CHECK(throws([&] { s.encode("", Value()); }, "needs a map"));  // a FlatTable as a value to encode: in run_lang

  // exact bytes for a small table: flatc's (fields by size, the vtable first)
  FlatSchema p;
  p.add("namespace t; table P { a: int; b: string; c: [short]; d: bool = true; } root_type P;");
  CHECK(hex(p.from_json("", R"({b: "hi"})")) == "0c000000080008000000040008000000040000000200000068690000");
  CHECK(p.to_json("", unhex("100000000c00140008000c00100007000c00000000000000960000001000000004000000020000000100feff0200000068690000")) ==
        R"({"a":150,"b":"hi","c":[1,-2],"d":false})");

  // numbers: ranges, enums by number, bit flags, floats and their specials
  FlatSchema fl;
  fl.add("struct V { x: float; } table T { v: V; f: float = 0.1; g: float; } root_type T;");
  CHECK(fl.to_json("", fl.from_json("", "{v: {x: 0.1}, g: 0.3}")) == R"({"v":{"x":0.1},"g":0.3})");  // flatc's text
  CHECK(fl.parse("", fl.from_json("", "{}")).get("f").as<double>() == 0.1);
  CHECK(throws([&] { s.from_json("", R"({name: "x", hp: 40000})"); }, "40000 is out of range for short"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", inventory: [256]})"); }, "out of range for ubyte"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", hp: 1.5})"); }, "expected an integer"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", color: "Purple"})"); }, "Color has no value Purple"));
  CHECK(s.to_json("", s.from_json("", R"({name: "x", color: 1, flags: 6})")) == R"({"name":"x","color":"Green","flags":"Swim Run"})");
  CHECK(s.to_json("", s.from_json("", R"({name: "x", flags: "Fly|Swim"})")) == R"({"name":"x","flags":"Fly Swim"})");
  CHECK(s.to_json("", s.from_json("", R"({name: "x", color: 7})")) == R"({"name":"x","color":7})");  // not in the enum
  CHECK(s.parse("", s.from_json("", R"({name: "x", ratio: NaN})")).get("ratio").as<double>() !=
        s.parse("", s.from_json("", R"({name: "x", ratio: NaN})")).get("ratio").as<double>());
  CHECK(std::isinf(s.parse("", s.from_json("", R"({name: "x", ratio: -Infinity})")).get("ratio").as<double>()));
  CHECK(throws([&] { t.table("pos"); }, "is no table"));  // a struct is read whole
  CHECK(s.decode("", s.from_json("", R"({name: "x", pos: {x: 0.1, y: 0, z: 0}})")).as<std::map<std::string, Value>>()["pos"]
            .as<std::map<std::string, double>>()["x"] == 0.1);  // a float as the shortest decimal that is the same float
  CHECK(s.parse("", s.from_json("", R"({name: "x", big: "18446744073709551615"})")).get("big").as<long long>() == -1);  // u64's bits

  // bytes: a string for [ubyte]
  CHECK(s.parse("", s.encode("", Value(nfcpoly::detail::Var::map(
                                       {"name", "inventory"}, {nfcpoly::detail::Var::string("x"), nfcpoly::detail::Var::string(std::string("\0\1\xff", 3))}))))
            .get("inventory")
            .as<std::vector<int>>() == std::vector<int>({0, 1, 255}));

  // types resolve as flatc resolves them, and when they are used: files in any order
  FlatSchema o;
  o.add("namespace a.b; table A { b: B; c: a.C; }");
  o.add("namespace a.b; table B { x: int; }");
  o.add("namespace a; table C { y: int; }");
  CHECK(o.to_json("a.b.A", o.from_json("a.b.A", R"({b: {x: 1}, c: {y: 2}})")) == R"({"b":{"x":1},"c":{"y":2}})");
  FlatSchema ids;
  ids.add("table I { b: int (id: 1); a: int (id: 0); u: U (id: 3); } table X { v: int; } union U { X } root_type I;");
  CHECK(ids.to_json("", ids.from_json("", R"({a: 1, b: 2, u_type: "X", u: {v: 3}})")) == R"({"a":1,"b":2,"u_type":"X","u":{"v":3}})");
  FlatSchema al;
  al.add("table X { v: int; } table Y { w: int; } union U { First: X, Second: X, Y } table H { u: U; } root_type H;");
  CHECK(al.to_json("", al.from_json("", R"({u_type: "Second", u: {v: 1}})")) == R"({"u_type":"Second","u":{"v":1}})");
  CHECK(al.parse("", al.from_json("", R"({u_type: "Y", u: {w: 2}})")).table("u")->type() == "Y");

  // a schema is a handle: a copy sees the types added later, and so does a table already parsed
  FlatSchema alias = o;
  o.add("table D { v: int; }");
  CHECK(alias.has("D"));
  CHECK(t.schema().has("game.sample.Weapon"));

  // schema errors
  CHECK(throws([] { FlatSchema().add("table X { a: int }"); }, "expected ';' at line 1"));
  CHECK(throws([] { FlatSchema().add("table X {} table X {}"); }, "redefinition of X at line 1"));
  CHECK(throws([] { FlatSchema().add("table X { a: int (id: 0); b: int (id: 2); } root_type X;").from_json("", "{}"); },
               "the ids of X are not 0 to 1"));
  CHECK(throws([] { FlatSchema().add("table X { a: int; a: int; }"); }, "field a declared twice at line 1"));
  CHECK(throws([] { FlatSchema().add("table X { a: int (id: 0); b: int; } root_type X;").from_json("", "{}"); }, "needs an id"));
  CHECK(throws([] { FlatSchema().add("struct S { s: string; } table X { s: S; } root_type X;").from_json("", "{s: {s: \"\"}}"); },
               "a struct holds scalars and structs"));
  CHECK(throws([] { FlatSchema().add("table T { x: int; } union U { T } table X { u: [U]; } root_type X;").from_json("", "{}"); },
               "vectors of unions are not supported"));
  CHECK(throws([] { FlatSchema().add("table X { y: Nope; } root_type X;").from_json("", "{y: {}}"); }, "unknown type Nope"));
  CHECK(throws([] { FlatSchema().from_json("", "{}"); }, "the schema has no root_type"));
  FlatSchema half;
  CHECK(throws([&] { half.add("table Good { a: int; } table Bad {"); }, "at line 1"));
  CHECK(!half.has("Good"));  // a file that does not parse adds nothing

  // value errors
  CHECK(throws([&] { s.from_json("", R"({hp: 1})"); }, "Monster.name is required"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", nope: 1})"); }, "Monster has no field nope"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", friendly: true})"); }, "Monster.friendly is deprecated"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", equipped: {name: "y"}})"); }, "needs equipped_type"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", pos: {x: 1, y: 2}})"); }, "is missing (a struct has every field)"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", pair: {a: 1, b: {x: 0, y: 0, z: 0}, c: [1]}})"); }, "expected an array of 3"));
  CHECK(throws([&] { s.from_json("", R"({name: 5})"); }, "expected a string, got integer"));
  CHECK(throws([&] { s.from_json("", R"({name: "x", tags: "a"})"); }, "expected an array"));
  CHECK(throws([&] { s.from_json("game.sample.Vec3", "{}"); }, "is no table"));
  CHECK(throws([&] { s.from_json("game.sample.Nope", "{}"); }, "unknown type game.sample.Nope"));
  CHECK(throws([&] { s.encode("", Value(nfcpoly::detail::Var::integer(3))); }, "needs a map"));
  std::string deep = "{name: \"x\"}";
  for (int k = 0; k < 80; ++k) deep = "{name: \"x\", child: " + deep + "}";
  CHECK(throws([&] { s.from_json("", deep); }, "nested too deeply"));

  // bad buffers are errors, not crashes
  CHECK(throws([&] { s.decode("", ""); }, "a bad buffer"));
  CHECK(throws([&] { s.decode("", unhex("ff000000")); }, "a bad buffer"));
  std::string cut = gold.substr(0, gold.size() - 8);
  CHECK(throws([&] { s.decode("", cut); }, "a bad buffer"));
  std::string bad_vt = gold;
  bad_vt[u32(gold, 0)] = '\x7f';  // the root table's vtable offset, far away
  CHECK(throws([&] { s.decode("", bad_vt); }, "a bad buffer"));
  CHECK(throws([&] { s.parse("", "xy"); }, "a bad buffer"));  // checked when parsed
  int bad_ones = 0;
  for (std::size_t k = 0; k < gold.size() * 8; ++k) {  // no bit flip reads out of bounds (run under ASan to see)
    std::string f = gold;
    f[k / 8] = static_cast<char>(f[k / 8] ^ (1 << (k % 8)));
    try {
      s.to_json("", f);
    } catch (const std::exception&) {
      ++bad_ones;
    }
  }
  CHECK(bad_ones > 0);
}

// ---- every language -----------------------------------------------------------------------------------------------------
struct Lg {
  const char* id;
  const char* let;    // how a snippet defines a global: %1 = %2
  const char* small;  // the value of kSmallJson
  const char* fld;    // a field of a decoded map: %1 the map, %2 the name
  bool go;            // capitalized names
  bool colon;         // Lua: t:get(...)
  bool objects;       // FlatTable objects can cross into the language (not astro)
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
  FlatSchema schema;
  schema.add(kSchema);
  Context ctx;
  ctx.enable_flatbuffers(schema);
  ctx.enable_flatbuffers();  // twice is fine: the first schema stays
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
  auto fb = [&](const std::string& f, const std::string& args) { return "flatbuffers." + m(f) + "(" + args + ")"; };
  auto meth = [&](const std::string& obj, const std::string& f, const std::string& args) {
    return obj + (lg.colon ? ":" : ".") + m(f) + "(" + args + ")";
  };
  auto let = [&](const std::string& name, const std::string& expr) { ctx.eval_void(id, fmt(lg.let, name, expr)); };
  auto bytes = [&](const std::string& expr) {  // a buffer from a script (JavaScript: a string or a Uint8Array)
    if (std::string(id) != "js") return ctx.eval<std::string>(id, expr);
    Value v = ctx.eval_value(id, "(x => typeof x === 'string' ? x : Array.from(x))(" + expr + ")");
    if (!v.is_array()) return v.as<std::string>();
    std::string out;
    for (int c : v.as<std::vector<int>>()) out += static_cast<char>(c);
    return out;
  };
  const std::string root = str("");
  const std::string expect = schema.from_json("", kSmallJson);
  const std::string gold = unhex(kFlatcMonster);

  // a script value to a buffer: the same bytes as the host makes
  CHECK(bytes(fb("encode", root + ", " + lg.small)) == expect);
  CHECK(bytes(fb("encode", str("game.sample.Monster") + ", " + lg.small)) == expect);
  CHECK(ctx.eval<bool>(id, fb("has", str("game.sample.Weapon"))) && !ctx.eval<bool>(id, fb("has", str("Weapon"))));
  CHECK(ctx.eval<std::vector<std::string>>(id, fb("types", "")).size() == 5);
  CHECK(ctx.eval<std::string>(id, fb("root_type", "")) == "game.sample.Monster");

  // flatc's buffer, decoded in the script
  ctx.set("gb", gold);
  CHECK(ctx.eval<std::string>(id, fb("identifier", "gb")) == "MONS");
  let("d", fb("decode", root + ", gb"));
  CHECK(ctx.eval<std::string>(id, fmt(lg.fld, "d", "name")) == "Orc");
  CHECK(ctx.eval<std::string>(id, fmt(lg.fld, "d", "flags")) == "Fly Run");
  Value dv = ctx.eval_value(id, "d");
  CHECK(dv.is_map());
  auto dm = dv.as<std::map<std::string, Value>>();
  CHECK(dm["weapons"].as<std::vector<std::map<std::string, Value>>>()[1]["damage"].as<int>() == 5);
  CHECK(dm["inventory"].as<std::vector<int>>()[3] == 255 && dm["ratio"].as<double>() == 0.25);
  // ... and encoded again, from the script's own value
  CHECK(schema.to_json("", bytes(fb("encode", root + ", d"))) == kMonsterCanon);
  CHECK(ctx.eval<std::string>(id, fb("to_json", root + ", gb")) == kMonsterCanon);
  CHECK(bytes(fb("from_json", root + ", " + str(kSmallJson))) == expect);

  // the script's own buffer back into the module (Python: bytes; JavaScript: a Uint8Array, since they are not UTF-8 text)
  CHECK(ctx.eval<std::string>(id, fb("to_json", root + ", " + fb("encode", root + ", " + lg.small))) == kSmallCanon);
  if (std::string(id) == "js") {
    CHECK(ctx.eval<std::string>(id, "flatbuffers.encode('', " + std::string(lg.small) + ").constructor.name") == "Uint8Array");
    CHECK(throws([&] { ctx.eval_void(id, "flatbuffers.decode('', [1, 2])"); }, "expected a buffer (a string), got Array"));
  }
  if (std::string(id) == "python")
    CHECK(ctx.eval<std::string>(id, "type(flatbuffers.encode('', " + std::string(lg.small) + ")).__name__") == "bytes");

  // types declared by the script are the host's too (the schema is shared)
  ctx.eval_void(id, fb("add", str("table Ping { n: int; }")));
  CHECK(schema.has("Ping"));
  CHECK(schema.to_json("Ping", bytes(fb("from_json", str("Ping") + ", " + str("{\"n\": 150}")))) == R"({"n":150})");

  // errors reach the host as themselves
  CHECK(throws([&] { ctx.eval_void(id, fb("from_json", root + ", " + str("{\"hp\": 1}"))); }, "Monster.name is required"));
  CHECK(throws([&] { ctx.eval_void(id, fb("add", str("table {"))); }, "flatbuffers"));
  CHECK(throws([&] { ctx.eval_void(id, fb("decode", root + ", " + str("xy"))); }, "a bad buffer"));

  if (!lg.objects) return;
  // a table read in place in the script
  let("t", fb("parse", root + ", gb"));
  CHECK(ctx.eval<std::string>(id, meth("t", "type", "")) == "game.sample.Monster");
  CHECK(ctx.eval<std::string>(id, meth("t", "get", "\"name\"")) == "Orc");
  CHECK(ctx.eval<long long>(id, meth("t", "get", "\"mana\"")) == 150);
  CHECK(!ctx.eval<bool>(id, meth("t", "has", "\"mana\"")) && ctx.eval<bool>(id, meth("t", "has", "\"maybe\"")));
  CHECK(ctx.eval<std::vector<std::string>>(id, meth("t", "keys", "")).size() == 16);
  CHECK(ctx.eval<std::string>(id, meth("t", "json", "")) == kMonsterCanon);
  CHECK(bytes(meth("t", "bytes", "")) == gold);
  CHECK(ctx.eval<long long>(id, meth("t", "size", "")) == static_cast<long long>(gold.size()));
  // a table field, and a vector of tables: FlatTable objects over the same bytes
  Value child = ctx.eval_value(id, meth("t", "get", "\"child\""));
  CHECK(child.as<FlatTable&>().get("name").as<std::string>() == "Kid");
  auto ws = ctx.eval<std::vector<Value>>(id, meth("t", "get", "\"weapons\""));
  CHECK(ws.size() == 2 && ws[1].as<FlatTable&>().get("damage").as<int>() == 5 && ws[0].as<FlatTable&>().get("damage").as<int>() == 3);
  let("eq", meth("t", "get", "\"equipped\"") + (lg.go ? ".(*FlatTable)" : ""));  // Go: get() gives `any`
  CHECK(ctx.eval<std::string>(id, meth("eq", "type", "")) == "game.sample.Weapon");
  CHECK(ctx.eval<std::string>(id, meth("eq", "get", "\"name\"")) == "Bow");
  // the plain values of a table
  CHECK(ctx.eval_value(id, meth("t", "value", "")).as<std::map<std::string, Value>>()["hp"].as<int>() == 300);
  // a FlatTable is a value of the encoder
  CHECK(bytes(fb("encode", root + ", t")) == schema.encode("", schema.decode("", gold)));
  CHECK(throws([&] { ctx.eval_void(id, meth("t", "get", "\"nope\"")); }, "Monster has no field nope"));

  // a host table in the script: the same object
  FlatTable ht = schema.parse("", expect);
  ctx.set("ht", ht);
  CHECK(ctx.eval<std::string>(id, meth("ht", "get", "\"name\"")) == "Orc");
  Value back = ctx.eval_value(id, "ht");
  CHECK(back.as<FlatTable&>().bytes() == expect);
}

#ifdef TEST_PHP
// PHP: statements over $variables (`return` gives the value), so its checks are written here, not through Lg.
static void php_checks() {
  g_lang = "php";
  FlatSchema schema;
  schema.add(kSchema);
  Context ctx;
  ctx.enable_flatbuffers(schema);
  const std::string expect = schema.from_json("", kSmallJson);
  const std::string gold = unhex(kFlatcMonster);
  const char* small =
      "['name' => 'Orc', 'hp' => 300, 'pos' => ['x' => 1, 'y' => 2, 'z' => 3], 'tags' => ['a', 'b'], 'inventory' => [1, 2],"
      " 'weapons' => [['name' => 'Axe', 'damage' => 5]], 'equipped_type' => 'Weapon', 'equipped' => ['name' => 'Bow'], 'color' => 'Red']";
  CHECK(ctx.eval<std::string>("php", "return $flatbuffers->encode('', " + std::string(small) + ");") == expect);
  ctx.set("gb", gold);
  CHECK(ctx.eval<std::string>("php", "$d = $flatbuffers->decode('', $gb); return $d['flags'];") == "Fly Run");
  CHECK(ctx.eval<int>("php", "return $d['weapons'][1]['damage'];") == 5);
  CHECK(ctx.eval<std::string>("php", "return $flatbuffers->to_json('', $gb);") == kMonsterCanon);
  CHECK(ctx.eval<std::string>("php", "$t = $flatbuffers->parse('', $gb); return $t->get('name');") == "Orc");
  CHECK(ctx.eval<int>("php", "return $t->get('weapons')[1]->get('damage');") == 5);
  CHECK(!ctx.eval<bool>("php", "return $t->has('mana');") && ctx.eval<long long>("php", "return $t->get('mana');") == 150);
  CHECK(ctx.eval<std::string>("php", "return $t->get('child')->get('equipped')->get('text');") == "hi");
  ctx.eval_void("php", "$flatbuffers->add('table Ping { n: int; }');");
  CHECK(schema.has("Ping") && schema.to_json("Ping", ctx.eval<std::string>("php", "return $flatbuffers->encode('Ping', ['n' => 150]);")) ==
                                  R"({"n":150})");
  CHECK(throws([&] { ctx.eval_void("php", "$flatbuffers->encode('Ping', ['m' => 1]);"); }, "Ping has no field m"));
}
#endif

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  host_checks();
#ifdef TEST_RUBY
  run({"ruby", "%1 = %2",
       "{\"name\" => \"Orc\", \"hp\" => 300, \"pos\" => {x: 1, y: 2, z: 3}, \"tags\" => [\"a\", \"b\"], \"inventory\" => [1, 2],"
       " \"weapons\" => [{name: \"Axe\", damage: 5}], \"equipped_type\" => \"Weapon\", \"equipped\" => {name: \"Bow\"}, \"color\" => \"Red\"}",
       "%1[\"%2\"]", false, false, true});
#endif
#ifdef TEST_LUA
  run({"lua", "%1 = %2",
       "{name = \"Orc\", hp = 300, pos = {x = 1, y = 2, z = 3}, tags = {\"a\", \"b\"}, inventory = {1, 2},"
       " weapons = {{name = \"Axe\", damage = 5}}, equipped_type = \"Weapon\", equipped = {name = \"Bow\"}, color = \"Red\"}",
       "%1.%2", false, true, true});
#endif
#ifdef TEST_AST
  run({"ast", "%1 = %2",
       "{name = \"Orc\", hp = 300, pos = {x = 1, y = 2, z = 3}, tags = {\"a\", \"b\"}, inventory = {1, 2},"
       " weapons = {{name = \"Axe\", damage = 5}}, equipped_type = \"Weapon\", equipped = {name = \"Bow\"}, color = \"Red\"}",
       "%1.%2", false, true, true});
#endif
#ifdef TEST_PYTHON
  run({"python", "%1 = %2",
       "{'name': 'Orc', 'hp': 300, 'pos': {'x': 1, 'y': 2, 'z': 3}, 'tags': ['a', 'b'], 'inventory': [1, 2],"
       " 'weapons': [{'name': 'Axe', 'damage': 5}], 'equipped_type': 'Weapon', 'equipped': {'name': 'Bow'}, 'color': 'Red'}",
       "%1[\"%2\"]", false, false, true});
#endif
#ifdef TEST_JS
  run({"js", "var %1 = %2",
       "({name: 'Orc', hp: 300, pos: {x: 1, y: 2, z: 3}, tags: ['a', 'b'], inventory: [1, 2],"
       " weapons: [{name: 'Axe', damage: 5}], equipped_type: 'Weapon', equipped: {name: 'Bow'}, color: 'Red'})",
       "%1.%2", false, false, true});
#endif
#ifdef TEST_GO
  run({"go", "%1 := %2",
       "map[string]any{\"name\": \"Orc\", \"hp\": 300, \"pos\": map[string]any{\"x\": 1, \"y\": 2, \"z\": 3}, \"tags\": []any{\"a\", \"b\"},"
       " \"inventory\": []int{1, 2}, \"weapons\": []any{map[string]any{\"name\": \"Axe\", \"damage\": 5}}, \"equipped_type\": \"Weapon\","
       " \"equipped\": map[string]any{\"name\": \"Bow\"}, \"color\": \"Red\"}",
       "%1.(map[string]any)[\"%2\"]", true, false, true});
#endif
#ifdef TEST_ASTRO
  run({"astro", "%1 = %2",
       "{name = \"Orc\", hp = 300, pos = {x = 1, y = 2, z = 3}, tags = {\"a\", \"b\"}, inventory = {1, 2},"
       " weapons = {{name = \"Axe\", damage = 5}}, equipped_type = \"Weapon\", equipped = {name = \"Bow\"}, color = \"Red\"}",
       "%1.%2", false, true, false});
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
