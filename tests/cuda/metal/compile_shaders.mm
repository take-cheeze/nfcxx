// tests/cuda/metal/instantgs.sh: compiles the shader of every kernel of the Metal images in the object files given and makes
// its pipeline, without running it. Status 1 when one fails, or a file has none.
#import <Metal/Metal.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
int main(int argc, char **argv) { @autoreleasepool {
  id<MTLDevice> d = MTLCreateSystemDefaultDevice();
  if (!d) { printf("SKIP: cuda metal: no device\n"); return 77; }
  int failed = 0;
  for (int a = 1; a < argc; a++) {
    std::ifstream f(argv[a], std::ios::binary); std::ostringstream ss; ss << f.rdbuf(); const std::string s = ss.str();
    int ok = 0, bad = 0, width = 0; std::string first;
    for (size_t at = s.find("NFCXXMT1"); at != std::string::npos; at = s.find("NFCXXMT1", at + 8)) {
      uint64_t n; if (at + 16 > s.size()) break; memcpy(&n, s.data() + at + 8, 8);
      if (n > s.size() - at - 16) continue;
      std::istringstream text(s.substr(at + 16, n)); const char *code = s.data() + at + 16 + n;
      for (std::string l; std::getline(text, l);) {
        std::istringstream t(l); std::string what, name; uint64_t off, size, args, shared, flags; char c;
        if (!(t >> what) || what != "kernel" || !(t >> name >> off >> c >> size >> args >> shared >> flags)) continue;
        NSString *src = [[NSString alloc] initWithBytes:code + off length:size encoding:NSUTF8StringEncoding];
        NSError *e = nil; MTLCompileOptions *o = [MTLCompileOptions new]; o.mathMode = MTLMathModeSafe;
        id<MTLLibrary> lib = [d newLibraryWithSource:src options:o error:&e];
        id<MTLComputePipelineState> p = nil;
        if (lib) {
          MTLFunctionConstantValues *v = [MTLFunctionConstantValues new]; uint bx = 256, one = 1;
          [v setConstantValue:&bx type:MTLDataTypeUInt atIndex:1]; [v setConstantValue:&one type:MTLDataTypeUInt atIndex:2]; [v setConstantValue:&one type:MTLDataTypeUInt atIndex:4];
          id<MTLFunction> fn = [lib newFunctionWithName:@"nfc_main" constantValues:v error:&e];
          if (fn) p = [d newComputePipelineStateWithFunction:fn error:&e];
        }
        if (p) { ok++; if ((flags & 1) && p.threadExecutionWidth != 32) width++; }
        else { bad++; if (first.empty()) { std::string m = e.localizedDescription.UTF8String; size_t q = m.find("error:"); first = name.substr(0, 60) + " : " + m.substr(q == std::string::npos ? 0 : q, 160); } }
      }
    }
    failed += bad != 0 || width != 0 || ok == 0;
    const char *base = strrchr(argv[a], '/');
    printf("%-30s %2d compile, %2d fail, %d warp kernels not 32 wide  %s\n", base ? base + 1 : argv[a], ok, bad, width, first.c_str());
  }
  return failed ? 1 : 0;
}}
