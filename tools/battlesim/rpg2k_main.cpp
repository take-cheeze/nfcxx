// battlesim-rpg2k: how players of different strength do in an RPG Maker 2000 battle, and one battle as a log.
//   battlesim-rpg2k [--battles N] [--playouts N]                                            the sample battle
//   battlesim-rpg2k --game DIR --troop N [--level L] [--gear PRICE] [--actors 1,2,3,4]      a battle of a real project
//   battlesim-rpg2k --game DIR [--level L] [--gear PRICE] [--actors ...]                    every troop, by the greedy rule
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "parallel.hpp"
#include "rpg2k_ldb.hpp"

using namespace battlesim;
using namespace battlesim::rpg2k;

static int usage() {
  return std::fprintf(stderr, "usage: battlesim-rpg2k [--battles N] [--playouts N] [--game DIR [--troop N] [--level L] [--gear PRICE] [--actors 1,2,3,4]]\n"), 2;
}

static State play(const Game& g, int who, int playouts, int i) {  // 0 random, 1 greedy rule, 2 flat Monte Carlo, 3 MCTS
  State s = g.start(mix(77, i));
  Rng rng{mix(99, i)};
  Mcts<Game> tree(g);
  while (!g.terminal(s)) {
    uint32_t a[kMaxActions];
    const int n = g.legal(s, a);
    const uint64_t seed = rng.next();
    g.apply(s, who == 0 ? a[rng.range(0, n - 1)] : who == 1 ? g.greedy(s, rng) : who == 2 ? flat_monte_carlo(g, s, playouts, seed) : tree.run(s, playouts, seed));
  }
  return s;
}

static void show_unit(const Database& d, int u, const char* worn) {
  const UnitDef& x = d.unit[u];
  std::printf("  %s: HP %d SP %d atk %d def %d spi %d agi %d%s%s\n", x.name.c_str(), x.hp, x.sp, x.stat[0], x.stat[1], x.stat[2], x.stat[3], *worn ? " | " : "", worn);
}

static int run(int argc, char** argv) {
  int battles = 60, playouts = 800, troop = 0;
  std::string dir;
  Project::Options o;
  for (int i = 1; i < argc; i += 2) {
    const std::string k = argv[i];
    if (i + 1 >= argc) return usage();
    const char* v = argv[i + 1];
    if (k == "--battles") battles = std::atoi(v);
    else if (k == "--playouts") playouts = std::atoi(v);
    else if (k == "--game") dir = v;
    else if (k == "--troop") troop = std::atoi(v);
    else if (k == "--level") o.level = std::atoi(v);
    else if (k == "--gear") o.gear = std::atoi(v);
    else if (k == "--actors") {
      o.actors.clear();
      for (const char* p = v; *p;) { char* e; const long n = std::strtol(p, &e, 10); if (e == p) return usage(); o.actors.push_back(int(n)); p = *e ? e + 1 : e; }
      if (o.actors.empty()) return usage();
    } else return usage();
  }
  if (battles <= 0 || playouts <= 0) return usage();
  Database db;
  if (dir.empty()) db = sample();
  else {
    const Project p(dir);
    if (!troop) {
      std::printf("%5s %6s %6s %7s  %s\n", "troop", "win %", "HP %", "turns", "enemies");
      for (int id : p.troops()) {
        Project::Battle b;
        try { b = p.battle(id, o); } catch (const std::exception& e) { std::printf("%5d %s\n", id, e.what()); continue; }
        b.db.allow_escape = false;
        const Game g(b.db);
        std::vector<State> end(battles);
        parallel(battles, [&](int i) { end[i] = play(g, 1, 0, i); });
        double win = 0, turns = 0, hp = 0, max = 0;
        for (const State& s : end) { win += s.result == Result::Victory, turns += s.turn; for (int u = 0; u < b.db.party; ++u) hp += s.unit[u].hp, max += b.db.unit[u].hp; }
        std::string who;
        for (int u = kParty; u < kParty + b.db.enemies; ++u) who += (who.empty() ? "" : ", ") + b.db.unit[u].name;
        std::printf("%5d %6.1f %6.1f %7.1f  %s%s\n", id, 100 * win / battles, 100 * hp / max, turns / battles, who.c_str(), b.notes.empty() ? "" : " *");
      }
      std::printf("* something of the troop is not modelled: --troop N tells what\n");
      return 0;
    }
    Project::Battle b = p.battle(troop, o);
    db = b.db;
    db.allow_escape = false;
    std::printf("troop %d: %s\n", troop, p.troop_name(troop).c_str());
    for (int u = 0; u < db.party; ++u) show_unit(db, u, b.equipment[u].c_str());
    for (int u = kParty; u < kParty + db.enemies; ++u) show_unit(db, u, "");
    for (const std::string& n : b.notes) std::printf("  note: %s\n", n.c_str());
  }
  const Game g(db);
  std::printf("state: %zu bytes, no heap\n", sizeof(State));
  {
    const int n = 20000;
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
    parallel(battles, [&](int i) { end[i] = play(g, who, playouts, i); });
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
  return 0;
}

int main(int argc, char** argv) {
  try { return run(argc, argv); } catch (const std::exception& e) { return std::fprintf(stderr, "battlesim-rpg2k: %s\n", e.what()), 1; }
}
