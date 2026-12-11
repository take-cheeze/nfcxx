// nfcffi in nfcpoly scripts. See nfcffi_poly.hpp.
#include "nfcffi_poly.hpp"

#include <climits>
#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../eval/nfceval_build.hpp"
#include "nfcffi.hpp"

namespace nfcffi {

namespace {

using Var = nfcpoly::detail::Var;  // the script value (nfcpoly::Value wraps it)

// The Value of a script value. Strings are kept in STRINGS, so their C strings outlive the call.
Value to_value(const Var& v, std::deque<std::string>& strings);
Var to_var(const Value& r);

// A script function (a Python callable, a Ruby Proc, ...) as a host callable: it runs with the converted arguments and its
// result comes back as a Value. The strings it returns are kept in the closure, so the C side may read them after the call.
Value script_callable(const Var& f) {
  auto strings = std::make_shared<std::deque<std::string>>();
  return Value::of_callable([f, strings](const std::vector<Value>& args) {
    std::vector<Var> argv;
    for (const Value& a : args) argv.push_back(to_var(a));
    return to_value(nfcpoly::detail::call_in(f, std::string(), argv), *strings);
  });
}

Value to_value(const Var& v, std::deque<std::string>& strings) {
  switch (v.kind()) {
    case Var::Nil:
      return Value::of_signed(0);
    case Var::Bool:
      return Value::of_signed(v.b() ? 1 : 0);
    case Var::Int:
      return Value::of_signed(v.i());
    case Var::Float:
      return Value::of_float(v.d());
    case Var::Str:
      strings.push_back(v.s());
      return Value::of_pointer(strings.back().c_str());
    case Var::Arr: {
      std::vector<unsigned char> bytes;
      for (const Var& e : v.a()) {
        if (e.kind() != Var::Int || e.i() < 0 || e.i() > 255) {
          throw Error("nfcffi: an array argument must hold bytes (integers 0..255), for a struct or union");
        }
        bytes.push_back(static_cast<unsigned char>(e.i()));
      }
      return Value::of_bytes(bytes.data(), bytes.size());
    }
    case Var::Script:
      return script_callable(v);
    default:
      throw Error(std::string("nfcffi: cannot pass a ") + v.kind_name() + " to a C function");
  }
}

// The script value of a call result.
Var to_var(const Value& r) {
  switch (r.kind()) {
    case Value::Kind::Signed:
      return Var::integer(r.as_signed());
    case Value::Kind::Unsigned:
      return Var::integer(static_cast<long long>(r.as_unsigned()));
    case Value::Kind::Float:
      return Var::real(r.as_float());
    case Value::Kind::Pointer:
      return r.as_pointer() == nullptr ? Var() : Var::integer(reinterpret_cast<long long>(r.as_pointer()));
    case Value::Kind::Bytes: {
      std::vector<Var> out;
      for (unsigned char b : r.as_bytes()) out.push_back(Var::integer(b));
      return Var::array(std::move(out));
    }
    default:
      return Var();
  }
}

Ffi& compiler() {
  static Ffi ffi;  // one driver and cache for the scripts of the process
  return ffi;
}

// The callbacks of ffi.cdef (nfcpoly's ffi.call of a function with a function-pointer parameter). The cdef text is the header
// of a Library that wraps the one function, compiled once per (text, name) and cached like any other build.
std::map<std::string, std::unique_ptr<Library>> cdef_libs;

nfcpoly::Value cdef_callback(const std::string& cdef, const std::string& name, const std::vector<nfcpoly::Value>& args) {
  const std::string key = name + '\n' + cdef;
  auto it = cdef_libs.find(key);
  if (it == cdef_libs.end()) {
    const std::string text = "#include <stddef.h>\n#include <stdint.h>\n" + cdef;
    const std::string dir = compiler().cache_dir();
    if (std::string err = nfceval::build::ensure_cache_dir(dir); !err.empty()) throw Error("nfcffi: " + err);
    const std::string header = dir + "/cdef-" + std::to_string(std::hash<std::string>{}(text)) + ".h";
    std::ofstream out(header, std::ios::binary);
    out << text;
    out.close();
    if (!out) throw Error("nfcffi: cannot write " + header);
    it = cdef_libs.emplace(key, std::make_unique<Library>(compiler().load(header, std::string(), {name}))).first;
  }
  const Library& lib = *it->second;
  const Declaration* d = nullptr;
  for (const Declaration& decl : lib.declarations()) {
    if (decl.name == name) d = &decl;
  }
  if (!d) throw Error("nfcffi: '" + name + "' is not a function of the ffi.cdef text");
  std::deque<std::string> strings;  // the C strings of the arguments, alive for the call
  std::vector<Value> values;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const Var& v = args[i].var();
    const char kind = i < d->param_kinds.size() ? d->param_kinds[i] : 'x';
    // An integer for a pointer (or a callback slot) is an address; the cdef text does not say more than the kind.
    if (v.kind() == Var::Int && (kind == 'p' || kind == 'c')) {
      values.push_back(Value::of_pointer(reinterpret_cast<const void*>(static_cast<std::intptr_t>(v.i()))));
    } else {
      values.push_back(to_value(v, strings));
    }
  }
  return nfcpoly::Value(to_var(lib.call(name, values)));
}

// Registered when this file is linked: a host without it gets the FfiError of nfcpoly.cpp for a callback.
[[maybe_unused]] const bool cdef_callbacks_registered = (nfcpoly::Context::set_ffi_callback_hook(&cdef_callback), true);

}  // namespace

void bind_poly(nfcpoly::Context& ctx) {
  ctx.def_class<Library>("FfiLibrary")
      .method("callable", &Library::callable)
      .method_fn("call", [](const Library& self, const std::string& name, const std::vector<nfcpoly::Value>& args) {
        std::deque<std::string> strings;
        std::vector<Value> values;
        for (const nfcpoly::Value& a : args) values.push_back(to_value(a.var(), strings));
        return nfcpoly::Value(to_var(self.call(name, values)));
      });
  // ffi_load(header, source, [names]): the names of the functions to wrap (default: every callable one).
  ctx.bind_fn("ffi_load", [](const std::string& header, const std::string& source, const nfcpoly::Value& only) {
    std::vector<std::string> names;
    if (!only.is_nil()) {
      for (const nfcpoly::Value& n : only.as<std::vector<nfcpoly::Value>>()) names.push_back(n.as<std::string>());
    }
    return compiler().load(header, source, names);
  }, 2);
}

}  // namespace nfcffi
