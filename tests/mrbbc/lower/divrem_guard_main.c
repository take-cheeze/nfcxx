/* cdiv and crem of divrem_guard.ir, as scripts/pathb-qbe-emit.rb emits them: every pair of the edge values gives C's result, and
 * a zero divisor and the most negative value by -1 abort (the emitter tests both divisors behind one compare). */
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#define TYPES(X) X(long, -9223372036854775807L - 1, 9223372036854775807L) X(int, -2147483647 - 1, 2147483647) X(short, -32768, 32767)
#define DECL(T, lo, hi) T cdiv_##T(T, T); T crem_##T(T, T);
TYPES(DECL)

static int bad, n;

static int aborts(void (*call)(long, long), long a, long b) {
  int st = 0;
  pid_t p;
  fflush(stdout);
  p = fork();
  if (p == 0) {
    call(a, b);
    _exit(0);
  }
  waitpid(p, &st, 0);
  return WIFSIGNALED(st);
}

#define CHECK(T, lo, hi)                                                                                               \
  static void div_##T(long a, long b) { volatile T r = cdiv_##T((T)a, (T)b); (void)r; }                               \
  static void rem_##T(long a, long b) { volatile T r = crem_##T((T)a, (T)b); (void)r; }                               \
  static void check_##T(void) {                                                                                       \
    volatile T v[] = {lo, lo + 1, -7, -2, -1, 0, 1, 2, 7, hi};                                                        \
    for (int i = 0; i < 10; i++)                                                                                      \
      for (int j = 0; j < 10; j++) {                                                                                  \
        T a = v[i], b = v[j];                                                                                         \
        n += 2;                                                                                                       \
        if (b == 0 || (a == v[0] && b == -1)) {                                                                       \
          if (!aborts(div_##T, a, b) || !aborts(rem_##T, a, b)) bad++, printf("no abort: " #T " %d %d\n", i, j);      \
        } else if (cdiv_##T(a, b) != (T)(a / b) || crem_##T(a, b) != (T)(a % b)) {                                    \
          bad++, printf("wrong: " #T " %d %d\n", i, j);                                                               \
        }                                                                                                             \
      }                                                                                                               \
  }
TYPES(CHECK)

int main(void) {
#define RUN(T, lo, hi) check_##T();
  TYPES(RUN)
  printf("%d cases, %d bad\n", n, bad);
  return bad != 0;
}
