#include <atomic>
#include <cstdio>
std::atomic<int> live;
struct S { int v; S() noexcept : v(1) { ++live; } ~S() { --live; } };
int main() {
#pragma omp parallel num_threads(4)
  { S a;
    { S b[2];
#pragma omp cancel parallel
    }
    printf("no\n"); }
  printf("%d\n", live.load()); 
#pragma omp parallel for collapse(2)
  for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { S x;
#pragma omp cancel for if(x.v)
    printf("no\n"); }
  printf("%d\n", live.load()); }
