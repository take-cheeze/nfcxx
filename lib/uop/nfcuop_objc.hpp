// The Objective-C runtime called from C++, for the Metal and Core ML back ends (nfcuop_metal.cpp, nfcuop_coreml.cpp): libobjc and the
// frameworks are opened with dlopen, so that the library builds with any C++ compiler on any system and links against none of
// them. Internal to the library.
#pragma once
#include <dlfcn.h>

#include <fstream>
#include <string>

#include "nfcuop.hpp"

namespace nfcuop {
namespace objc {

using id = void*;
using SEL = void*;

struct Runtime {
  bool ok = false;
  id (*getClass)(const char*) = nullptr;
  SEL (*registerName)(const char*) = nullptr;
  void* (*push)() = nullptr;
  void (*pop)(void*) = nullptr;
  void* msg = nullptr;   // objc_msgSend
};

inline const Runtime& rt() {
  static const Runtime r = [] {
    Runtime x;
#ifdef __APPLE__
    void* h = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
    dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_NOW | RTLD_GLOBAL);
    if (!h) return x;
    x.getClass = reinterpret_cast<id (*)(const char*)>(dlsym(h, "objc_getClass"));
    x.registerName = reinterpret_cast<SEL (*)(const char*)>(dlsym(h, "sel_registerName"));
    x.push = reinterpret_cast<void* (*)()>(dlsym(h, "objc_autoreleasePoolPush"));
    x.pop = reinterpret_cast<void (*)(void*)>(dlsym(h, "objc_autoreleasePoolPop"));
    x.msg = dlsym(h, "objc_msgSend");
    x.ok = x.getClass && x.registerName && x.push && x.pop && x.msg;
#endif
    return x;
  }();
  return r;
}

// [obj sel args...], with the argument types as given (they must be the method's own: NSUInteger is unsigned long, BOOL is bool)
template <typename R = id, typename... A>
R send(id obj, const char* sel, A... args) {
  return reinterpret_cast<R (*)(id, SEL, A...)>(rt().msg)(obj, rt().registerName(sel), args...);
}
inline id cls(const char* name) { return rt().getClass(name); }

inline id str(const std::string& s) { return send(cls("NSString"), "stringWithUTF8String:", s.c_str()); }
inline std::string text(id s) {
  const char* c = s ? send<const char*>(s, "UTF8String") : nullptr;
  return c ? c : "";
}
inline std::string error_text(id err) { return err ? text(send(err, "localizedDescription")) : "no reason given"; }
inline void release(id o) {
  if (o) send<void>(o, "release");
}
inline id retain(id o) { return o ? send(o, "retain") : nullptr; }

struct Pool {   // @autoreleasepool
  void* p = rt().push();
  ~Pool() { rt().pop(p); }
  Pool() = default;
  Pool(const Pool&) = delete;
  Pool& operator=(const Pool&) = delete;
};

inline void write_file(const std::string& path, const std::string& data) {
  std::ofstream f(path, std::ios::binary);
  f.write(data.data(), static_cast<std::streamsize>(data.size()));
  if (!f.flush()) throw Error("cannot write " + path);
}

inline void remove_tree(const std::string& path) {   // a folder the caller made, and what is in it
  if (path.empty()) return;
  Pool pool;
  id err = nullptr;
  send<bool>(send(cls("NSFileManager"), "defaultManager"), "removeItemAtPath:error:", str(path), &err);
}

}  // namespace objc
}  // namespace nfcuop
