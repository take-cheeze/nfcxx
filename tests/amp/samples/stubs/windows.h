// Stand-in for the few declarations of <windows.h> and MSVC's library that the host code of the C++ AMP book's samples
// uses. Only for building them (docs/notes/amp-handoff.md); put this directory on the include path for that alone.
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <iterator>
#include <string>
typedef union { long long QuadPart; } LARGE_INTEGER;
inline int QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 1000000000LL; return 1; }
inline int QueryPerformanceCounter(LARGE_INTEGER *c) {
  c->QuadPart = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  return 1;
}
typedef unsigned DWORD;
typedef int BOOL;
typedef wchar_t WCHAR;
typedef char TCHAR;
typedef char _TCHAR;
#define _T(x) x
#define _tmain main
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define __cdecl
#define __stdcall
#define WINAPI
inline void Sleep(DWORD) {}
// windows.h has min and max macros
using std::min;
using std::max;
namespace stdext {
template <class P> P make_checked_array_iterator(P p, size_t) { return p; }
template <class P> struct checked_array_iterator {
  typedef std::random_access_iterator_tag iterator_category;
  typedef decltype(+*P()) value_type;
  typedef decltype(*P()) reference;
  typedef P pointer;
  typedef std::ptrdiff_t difference_type;
  P p;
  checked_array_iterator(P q, size_t) : p(q) {}
  reference operator*() const { return *p; }
  checked_array_iterator &operator++() { ++p; return *this; }
  difference_type operator-(const checked_array_iterator &o) const { return p - o.p; }
  bool operator==(const checked_array_iterator &o) const { return p == o.p; }
  bool operator!=(const checked_array_iterator &o) const { return p != o.p; }
};
}
