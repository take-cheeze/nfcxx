// Path B IR text that the bytecode producers write the same way (tools/mrbbc, tools/yarvbc, tools/lua54bc, tools/quickjs,
// tools/mpy, tools/cpython): the bytes of a string literal, and the tag and payload of a 16-byte tagged value. Nothing here
// knows an opcode or a runtime.
#pragma once

#include <cstdio>
#include <string>

namespace pathb_text {

// The bytes of a string as the text of an IR (string "...") literal: printable ASCII as it is (a quote and a backslash
// escaped), any other byte as three octal digits. The emitters' read_string takes exactly those escapes.
inline std::string ir_escape(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  char buf[8];
  for (unsigned char ch : s) {
    if (ch == '"' || ch == '\\') {
      out += '\\';
      out += static_cast<char>(ch);
    } else if (ch >= 0x20 && ch < 0x7f) {
      out += static_cast<char>(ch);
    } else {
      std::snprintf(buf, sizeof buf, "\\%03o", static_cast<unsigned>(ch));
      out += buf;
    }
  }
  return out;
}

// A tagged value: a tag byte at offset 0 and an 8-byte payload at offset 8 (Lua's LV, the mrbbc runtime's 16-byte MV).
// C is the producer's state of the function it writes: c.fresh() is a new register, c.line(text) one instruction.

// The tag byte of the value at addr, loaded into a fresh register.
template <class C>
std::string load_tag(C &c, const std::string &addr) {
  std::string p = c.fresh(), t = c.fresh();
  c.line("(let " + p + " (ptr unsigned_char) (offset " + addr + " 0))");
  c.line("(let " + t + " unsigned_char (load unsigned_char " + p + "))");
  return t;
}

// A bool register: the tag register tag_reg equals tag.
template <class C>
std::string tag_is(C &c, const std::string &tag_reg, int tag) {
  std::string b = c.fresh();
  c.line("(let " + b + " bool (eq unsigned_char " + tag_reg + " (const unsigned_char " + std::to_string(tag) + ")))");
  return b;
}

template <class C>
void store_tag(C &c, const std::string &dst, int tag) {
  std::string p = c.fresh();
  c.line("(let " + p + " (ptr unsigned_char) (offset " + dst + " 0))");
  c.line("(store unsigned_char " + p + " (const unsigned_char " + std::to_string(tag) + "))");
}

// The payload of the value at addr as the IR type (long, double, ...), loaded into a fresh register.
template <class C>
std::string load_value(C &c, const std::string &addr, const std::string &type) {
  std::string p = c.fresh(), v = c.fresh();
  c.line("(let " + p + " (ptr " + type + ") (offset " + addr + " 8))");
  c.line("(let " + v + " " + type + " (load " + type + " " + p + "))");
  return v;
}

template <class C>
void store_value(C &c, const std::string &dst, const std::string &type, const std::string &value) {
  std::string p = c.fresh();
  c.line("(let " + p + " (ptr " + type + ") (offset " + dst + " 8))");
  c.line("(store " + type + " " + p + " " + value + ")");
}

}  // namespace pathb_text
