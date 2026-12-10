/* The function-like macros MinGW-w64's gcc predefines (x86_64-w64-mingw32-g++ -dM -E): the front end's predefined-macro table
   (lib_mingw64, scripts/win-predef.rb) holds object-like ones only. scripts/pathb-dump.rb includes this first for --target=mingw64. */
#define __declspec(x) __attribute__((x))
#define __INTMAX_C(c) c ## LL
#define __UINTMAX_C(c) c ## ULL
