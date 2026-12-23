/* without OpenMP: loops and atomics whose code the tests here found wrong */
#include <pthread.h>
#include <stdio.h>
static int hit[1000];
static short sh;
static unsigned char ch;
__attribute__((noinline)) static void down(int n)
{
  unsigned long k = 0, e = (unsigned long)n;
  int i = n - 1;
  for (; k < e; i += -1, k++) hit[i]++;    /* the step is an addition of -1 */
}
static void *add(void *p)
{
  int i;
  for (i = 0; i < 20000; i++) {
    short e = __atomic_load_n(&sh, __ATOMIC_SEQ_CST);
    unsigned char c = __atomic_load_n(&ch, __ATOMIC_SEQ_CST);
    while (!__atomic_compare_exchange_n(&sh, &e, (short)(e + 1), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) ;
    while (!__atomic_compare_exchange_n(&ch, &c, (unsigned char)(c + 1), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) ;
  }
  return p;
}
int main(void)
{
  int i, s = 0;
  pthread_t t[4];
  down(900);
  for (i = 0; i < 1000; i++) s += hit[i] == (i < 900);
  printf("down %d\n", s);
  for (i = 0; i < 4; i++) pthread_create(&t[i], NULL, add, NULL);
  for (i = 0; i < 4; i++) pthread_join(t[i], NULL);
  printf("exchange %d %d\n", (unsigned short)sh, ch);
  return 0;
}
