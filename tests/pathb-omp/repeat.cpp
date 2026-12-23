#include <cstdio>
#include <stdexcept>
#include <vector>
struct W { int n = 4; std::vector<int> d = std::vector<int>(40, 2);
int a() { int s = 0;
#pragma omp parallel num_threads(n) reduction(+ : s)
#pragma omp for schedule(dynamic, n / 2)
    for (int x : d) s += x * n;
 return s; }
int b() { int s = 0;
#pragma omp parallel for num_threads(2) reduction(+ : s)
    for (auto it = d.begin(); it != d.end(); ++it) { try { if (*it == 2) throw std::runtime_error("x"); } catch (const std::exception &) { s++; } }
 return s; }
int c() { int s = 0;
#pragma omp parallel num_threads(n) reduction(+ : s)
#pragma omp for schedule(dynamic, n / 2)
    for (int x : d) s += x * n;
#pragma omp parallel for num_threads(2) reduction(+ : s)
    for (auto it = d.begin(); it != d.end(); ++it) { s++; }
 return s; }
int e() { int s = 0;
#pragma omp parallel num_threads(n) reduction(+ : s)
#pragma omp for schedule(dynamic, n / 2)
    for (int x : d) s += x * n;
#pragma omp parallel for num_threads(2) reduction(+ : s)
    for (auto it = d.begin(); it != d.end(); ++it) { try { if (*it == 2) throw std::runtime_error("x"); } catch (const std::exception &) { s++; } }
 return s; }
};
int main() { W w; int bad[4] = { 0 }, l = 0;
 for (int i = 0; i < 400; i++) { bad[0] += w.a() != 320; bad[1] += w.b() != 40; int q = w.c(); if (q != 360) { bad[2]++; l = q; } bad[3] += w.e() != 360; }
 printf("%d %d %d %d last %d\n", bad[0], bad[1], bad[2], bad[3], l); }
