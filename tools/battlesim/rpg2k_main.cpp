// battlesim-rpg2k: how players of different strength do in the sample RPG Maker 2000 battle, and one battle as a log.
//   battlesim-rpg2k [battles] [playouts]
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "parallel.hpp"
#include "rpg2k.hpp"

using namespace battlesim;
using namespace battlesim::rpg2k;

int main(int argc, char** argv) {
  const int battles = argc > 1 ? std::atoi(argv[1]) : 60, playouts = argc > 2 ? std::atoi(argv[2]) : 800;
  if (battles <= 0 || playouts <= 0) return std::fprintf(stderr, "usage: %s [battles] [playouts]\n", argv[0]), 2;
  const Database db = sample();
  const Game g(db);
  std::printf("state: %zu bytes, no heap\n", sizeof(State));
  {
    const int n = 40000;
    const auto t0 = std::chrono::steady_clock::now();
    long turns = 0;
    for (int i = 0; i < n; ++i) {
      State s = g.start(i);
      Rng policy{mix(i, 1)};
      while (!g.terminal(s)) g.apply(s, g.rollout(s, policy));
      turns += s.turn;
    }
    const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("playouts: %.0f per second and core, %.1f turns each\n\n", n / dt, double(turns) / n);
  }
  const char* names[] = {"random", "greedy rule", "flat Monte Carlo", "MCTS"};
  std::printf("%-18s %7s %8s %7s %7s\n", "player", "win %", "+-", "value", "turns");
  for (int who = 0; who < 4; ++who) {
    std::vector<State> end(battles);
    parallel(battles, [&](int i) {
      State s = g.start(mix(77, i));
      Rng rng{mix(99, i)};
      Mcts<Game> tree(g);
      while (!g.terminal(s)) {
        uint32_t a[kMaxActions];
        const int n = g.legal(s, a);
        const uint64_t seed = rng.next();
        g.apply(s, who == 0 ? a[rng.range(0, n - 1)] : who == 1 ? g.greedy(s, rng) : who == 2 ? flat_monte_carlo(g, s, playouts, seed) : tree.run(s, playouts, seed));
      }
      end[i] = s;
    });
    double win = 0, value = 0, turns = 0;
    for (const State& s : end) win += s.result == Result::Victory, value += g.value(s), turns += s.turn;
    const double p = win / battles;
    std::printf("%-18s %7.1f %8.1f %7.3f %7.1f\n", names[who], 100 * p, 196 * std::sqrt(p * (1 - p) / battles), value / battles, turns / battles);
  }

  std::printf("\none battle, MCTS:\n");
  State s = g.start(5);
  Mcts<Game> tree(g);
  uint64_t seed = 1;
  for (int turn = -1; !g.terminal(s);) {
    if (s.turn != turn) {
      turn = s.turn;
      std::printf("turn %d |", turn + 1);
      for (int u = 0; u < kUnits; ++u) if (s.unit[u].present) std::printf(" %s %d", db.unit[u].name.c_str(), s.unit[u].hp);
      std::printf("\n");
    }
    const uint32_t a = tree.run(s, playouts, seed++);
    std::printf("    %s: %s\n", db.unit[s.cursor].name.c_str(), describe(db, a).c_str());
    g.apply(s, a);
  }
  std::printf("%s after %d turns\n", s.result == Result::Victory ? "victory" : s.result == Result::Escaped ? "escaped" : "defeat", s.turn);
}
