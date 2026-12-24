// battlesim-nightreign: the fight against Gladius by player skill and loadout, then routes for whole expeditions.
//   battlesim-nightreign [expeditions] [playouts]
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "nightreign.hpp"

using namespace battlesim;
using namespace battlesim::nightreign;

struct Summary { double win, seconds, flasks, downs; };

static Summary many(const Party& p, const Enemy& e, const Loadout& l, int n = 1000) {
  const Fight f(p, e, l);
  std::vector<Outcome> o(n);
  parallel(n, [&](int i) { o[i] = f.run(mix(1, i)); });
  Summary s{};
  for (const Outcome& x : o) s.win += x.won, s.seconds += x.ms / 1000.0, s.flasks += x.flasks, s.downs += x.downs;
  return {100 * s.win / n, s.seconds / n, s.flasks / n, s.downs / n};
}

int main(int argc, char** argv) {
  const int runs = argc > 1 ? std::atoi(argv[1]) : 300, playouts = argc > 2 ? std::atoi(argv[2]) : 400;
  if (runs <= 0 || playouts <= 0) return std::fprintf(stderr, "usage: %s [expeditions] [playouts]\n", argv[0]), 2;
  std::printf("Most fight numbers are ASSUMED (nightreign.hpp): compare rows, do not read them as the game's odds.\n\n");
  const Enemy boss = gladius();
  std::printf("Gladius, rare weapon, 6 flasks: win %% by level\n%-24s", "");
  for (int level = 6; level <= 15; level += 3) std::printf("%8d", level);
  std::printf("\n");
  for (const Skill& skill : {kNovice, kAverage, kExpert})
    for (int size : {1, 3}) {
      Party p;
      p.size = size, p.skill = skill;
      std::printf("%-8s %-15s", skill.name, size == 1 ? "alone" : "three");
      for (int level = 6; level <= 15; level += 3) std::printf("%8.1f", many(p, boss, {level, 2, 6, false}).win);
      std::printf("\n");
    }
  std::printf("\nthree average players at level 12: what one change is worth\n%-24s %6s %8s %7s %6s\n", "", "win %", "seconds", "flasks", "downs");
  const struct { const char* name; Loadout l; } what[] = {
      {"base", {12, 2, 6, false}}, {"+1 level", {13, 2, 6, false}}, {"+1 flask each", {12, 2, 7, false}}, {"legendary weapon", {12, 3, 6, false}}, {"holy weapon", {12, 2, 6, true}}};
  for (const auto& w : what) {
    const Summary s = many(Party{}, boss, w.l, 4000);
    std::printf("%-24s %6.1f %8.0f %7.1f %6.1f\n", w.name, s.win, s.seconds, s.flasks, s.downs);
  }

  const auto t0 = std::chrono::steady_clock::now();
  const FightTable table(Party{}, 7);
  std::printf("\nfight table: %.1f s\n\nexpeditions, %d random maps\n%-18s %10s %8s %7s %7s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(),
              runs, "router", "clear %", "+-", "level", "final %");
  const char* names[] = {"random", "rule of thumb", "flat Monte Carlo", "MCTS"};
  for (int who = 0; who < 4; ++who) {
    std::vector<Run> end(runs);
    parallel(runs, [&](int i) {
      const Map map = random_map(mix(3, i));
      const Expedition g(map, table);
      Mcts<Expedition> tree(g);
      Run r = g.start(mix(4, i));
      Rng rng{mix(5, i)};
      while (!g.terminal(r)) {
        uint32_t a[kMaxActions];
        const int n = g.legal(r, a);
        const uint64_t seed = rng.next();
        g.apply(r, who == 0 ? a[rng.range(0, n - 1)] : who == 1 ? g.greedy(r) : who == 2 ? flat_monte_carlo(g, r, playouts, seed) : tree.run(r, playouts, seed));
      }
      end[i] = r;
    });
    double sum = 0, square = 0, level = 0, final = 0;
    for (const Run& r : end) sum += r.result, square += r.result * r.result, level += r.l.level, final += r.result > 0;
    const double mean = sum / runs;
    std::printf("%-18s %10.1f %8.1f %7.1f %7.1f\n", names[who], 100 * mean, 196 * std::sqrt((square / runs - mean * mean) / runs), level / runs, 100 * final / runs);
  }

  std::printf("\none route, MCTS:\n");
  const Map map = random_map(mix(3, 0));
  const Expedition g(map, table);
  Mcts<Expedition> tree(g);
  Run r = g.start(11);
  for (uint64_t seed = 1; !g.terminal(r); ++seed) {
    const uint32_t a = tree.run(r, playouts, seed);
    const int day = r.day, clock = int(r.clock);
    g.apply(r, a);
    std::printf("day %d %2d:%02d  %-10s -> level %2d, weapon %d%s, flasks %d/%d, runes %d\n", day + 1, clock / 60, clock % 60, g.describe(a).c_str(), r.l.level,
                r.l.tier, r.l.holy ? " holy" : "", r.flasks, r.l.flasks, r.runes);
  }
  std::printf("chance against the Nightlord: %.0f %%\n", 100 * r.result);
}
