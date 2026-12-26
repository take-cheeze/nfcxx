// The playouts of rpg2k.rb in C++: same random numbers, same checksum. Build with -DBATTLESIM_XORSHIFT32.
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "rpg2k.hpp"

#ifndef BATTLESIM_XORSHIFT32
#error "rpg2k.rb draws xorshift32 numbers: -DBATTLESIM_XORSHIFT32"
#endif

int main(int argc, char** argv) {
  using namespace battlesim;
  const rpg2k::Database db = rpg2k::sample();
  const rpg2k::Game g(db);
  const int n = argc > 1 ? std::atoi(argv[1]) : 2000;
  uint32_t sum = 0;
  const auto from = std::chrono::steady_clock::now();
  for (int i = 0; i < n; ++i) {
    rpg2k::State s = g.start(i);
    Rng policy;
    policy.seed(uint64_t(i) + 1000003);
    while (!g.terminal(s)) g.apply(s, g.rollout(s, policy));
    sum = sum * 31 + s.turn * 1000 + s.unit[0].hp + int(s.result);
  }
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
  std::printf("checksum %u\n", sum);
  std::fprintf(stderr, "%.0f playouts per second\n", n / took);
}
