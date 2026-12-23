// The second unit of tests/realworld/run_json.sh's -flto build: json_main.cpp is compiled with -Dmain=json_main, and this
// unit's main runs it and then uses the library itself, so that both units have their own copies of its templates and the link
// merges them. Its output is compared with the host compiler's build of the same two units.
#include <nlohmann/json.hpp>
#include <iostream>
#include <sstream>
#include <vector>
using json = nlohmann::json;

int json_main();

namespace {
// the same name as nothing in the other unit, with a virtual function of the library to override (the sax interface)
struct Counter : nlohmann::json_sax<json> {
  int keys = 0, numbers = 0, others = 0;
  bool null() override { return ++others; }
  bool boolean(bool) override { return ++others; }
  bool number_integer(number_integer_t) override { return ++numbers; }
  bool number_unsigned(number_unsigned_t) override { return ++numbers; }
  bool number_float(number_float_t, const string_t &) override { return ++numbers; }
  bool string(string_t &) override { return ++others; }
  bool binary(binary_t &) override { return ++others; }
  bool start_object(std::size_t) override { return true; }
  bool key(string_t &) override { return ++keys; }
  bool end_object() override { return true; }
  bool start_array(std::size_t) override { return true; }
  bool end_array() override { return true; }
  bool parse_error(std::size_t at, const std::string &, const json::exception &) override {
    std::cout << "sax error at " << at << '\n';
    return false;
  }
};
}  // namespace

int main() {
  if (int rc = json_main()) return rc;
  const char *text = R"({"a": [1, -2, 3.5, null], "b": {"c": "x", "d": [true, 1e3]}})";
  Counter c;
  nlohmann::json_sax<json> *sax = &c;
  std::cout << json::sax_parse(text, sax) << ' ' << c.keys << ' ' << c.numbers << ' ' << c.others << '\n';
  std::cout << json::sax_parse("[1, 2", sax) << '\n';
  json j = json::parse(text);
  std::ostringstream os;
  os << j.dump() << j.dump(2);
  std::cout << os.str() << '\n';
  try {
    j.at("b").at("missing");
  } catch (const json::out_of_range &e) {
    std::cout << e.what() << '\n';
  }
  std::vector<std::uint8_t> v = json::to_cbor(j);
  std::cout << v.size() << ' ' << (json::from_cbor(v) == j) << '\n';
}
