// num_threads with more than two numbers: one for each level of the regions inside, wherever they are.
#include <omp.h>
#include <cstdio>

int level[8], most[8];
void note() {
  int l = omp_get_level(), m = omp_get_max_threads();
#pragma omp atomic
  level[l]++;
#pragma omp critical
  if (m > most[l]) most[l] = m;
}
void show(const char *what) {
  std::printf("%s", what);
  for (int i = 1; i < 8; i++)
    if (level[i] > 0) std::printf(" %d:%d/%d", i, level[i], most[i]);
  std::puts("");
  for (int &x : level) x = 0;
  for (int &x : most) x = 0;
}

void deeper(int n) {
  if (n == 0) return;
#pragma omp parallel
  {
    note();
    deeper(n - 1);
  }
}

int main() {
  int two = 2;
  omp_set_dynamic(0);
  omp_set_max_active_levels(5);
  omp_set_num_threads(3);

#pragma omp parallel num_threads(two, two + 1, 1, 2)
  {
    note();
    deeper(4);      // the last number stays for the levels below
  }
  show("list");

  // after it: the program's own number again, in all threads
#pragma omp parallel
  note();
  show("after");

  // a region inside with a number of its own takes one out of the list, one with a list has only that
#pragma omp parallel num_threads(2, 4, 3)
  {
    note();
#pragma omp parallel num_threads(1)
    {
      note();
      deeper(1);
    }
  }
  show("own");
#pragma omp parallel num_threads(2, 4, 3)
  {
    note();
#pragma omp parallel num_threads(1, 2)
    {
      note();
      deeper(2);
    }
  }
  show("own list");

  // omp_set_num_threads changes the first number of what is left
#pragma omp parallel num_threads(1, 4, 3)
  {
    omp_set_num_threads(2);
    deeper(2);
  }
  show("set");

  // tasks, also those that run at the end of the region
#pragma omp parallel num_threads(2, 1, 3)
  {
    note();
#pragma omp single nowait
    for (int i = 0; i < 4; i++)
#pragma omp task
      deeper(2);
  }
  show("tasks");

  // strict is about the first number; a loop; cancellation
  int sum = 0;
#pragma omp parallel for num_threads(strict : 2, 1, 2) reduction(+ : sum)
  for (int i = 0; i < 4; i++) {
    sum += i;
    deeper(2);
  }
  show("for");
  std::printf("%d\n", sum);
#pragma omp parallel num_threads(4, 1, 2)
  {
#pragma omp cancel parallel
    deeper(1);
  }
#pragma omp parallel num_threads(2)
  deeper(1);
  show("last");
}
