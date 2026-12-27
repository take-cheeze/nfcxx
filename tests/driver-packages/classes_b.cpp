#include "classes.h"
extern "C" int printf(const char *, ...);
extern "C" int memcmp(const void *, const void *, unsigned long);
extern "C" void *memset(void *, int, unsigned long);
template<class T> struct len { static constexpr int v = sizeof(T); };
template<> struct len<A> { static constexpr int v = 4; }; template<> struct len<B> { static constexpr int v = 12; };
template<> struct len<E> { static constexpr int v = 8; }; template<> struct len<F> { static constexpr int v = 8; };
template<> struct len<H9> { static constexpr int v = 10; }; template<> struct len<H6> { static constexpr int v = 6; };
template<> struct len<D> { static constexpr int v = 4; }; template<> struct len<H7> { static constexpr int v = 2; }; template<> struct len<H10> { static constexpr int v = 2; };
int bad;
template<class T> T make() { T t; memset(&t, 0, sizeof t); for (unsigned i = 0; i < sizeof t; i += 2) ((unsigned char *)&t)[i + 1] = (unsigned char)(0x3c + i / 2), ((unsigned char *)&t)[i] = (unsigned char)(i + 1); return t; }
#define RUN(T) { T t = make<T>(); int ok = 0; T u = id_##T(1, t, 2, 3, &ok); if (!ok || memcmp(&t, &u, len<T>::v)) printf("bad " #T " %d\n", ok), bad++; \
  T w = va_##T(1, t, 7, 8.0); if (memcmp(&t, &w, len<T>::v)) printf("bad va " #T "\n"), bad++; }
int main() { ALL(RUN)
  M m = va_M(1, 5, M{1, 2, 3, 4}); if (m.a != 1 || m.d != 4) printf("bad M\n"), bad++;
  int q = vs(6, 1, B{1, 2, 3}, 2, B{2, 3, 4}, 3, B{3, 4, 5}, 4, B{4, 5, 6}, 5, B{5, 6, 7}, 6, B{6, 7, 8}); if (q != 9255) printf("bad vs %d\n", q), bad++;
  printf("%d bad\n", bad); return bad; }
