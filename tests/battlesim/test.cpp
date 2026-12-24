// Checks of tools/battlesim: hand-computed RPG Maker 2000 formulas and rules, the fight and expedition models, and the search.
#include <cstdio>
#include <cstring>

#include "../../tools/battlesim/nightreign.hpp"
#include "../../tools/battlesim/rpg2k.hpp"

using namespace battlesim;

static int failed = 0;
#define CHECK(c) ((c) ? (void)0 : (void)(++failed, std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c)))

static rpg2k::Database duel() {  // one against one, nothing random but the dice of the rule under test
  using namespace rpg2k;
  Database d;
  d.party = d.enemies = 1;
  d.attributes.resize(3), d.attributes[1].magical = d.attributes[2].magical = true;
  d.states.resize(4);
  d.states[0].priority = 100, d.states[0].restriction = Restriction::DoNothing;
  d.states[1].priority = 60, d.states[1].restriction = Restriction::DoNothing, d.states[1].hold_turns = 200;
  d.states[2].priority = 50, d.states[2].hp_lose = 500, d.states[2].halves = 1 << Atk, d.states[2].hold_turns = 200;
  d.states[3].priority = 55, d.states[3].seal_magical = 1, d.states[3].hold_turns = 200;
  for (int u : {0, 4}) {
    UnitDef& x = d.unit[u];
    x.hp = 900, x.sp = 50, x.hit = 100, x.crit_permille = 0;
    x.stat[Atk] = 101, x.stat[Def] = 83, x.stat[Spi] = 97, x.stat[Agi] = 100;
  }
  d.unit[4].actions = {{Basic::Nothing}};
  return d;
}

static void formulas() {
  using namespace rpg2k;
  Database d = duel();
  const Game g(d);
  State s = g.start(1);
  CHECK(g.attack_base(s, 0, 4) == 50 - 20);  // 101 / 2 - 83 / 4, both truncated
  CHECK(g.attack_base(s, 0, 4, true) == 90);
  CHECK(g.attack_base(s, 0, 4, false, true) == 60);
  Skill k;
  k.power = 10, k.physical = 7, k.magical = 9;
  CHECK(g.skill_base(s, 0, 4, k) == 10 + 35 + 21 - 14 - 10);  // 707/20, 873/40, 581/40, 873/80
  k.ignore_defense = true;
  CHECK(g.skill_base(s, 0, 4, k) == 66);
  k.attributes = 7;  // physical rank A 300 %, magical ranks D 50 % and B 200 %: the better magical one, times the physical one
  d.unit[4].attribute_rank[0] = 0, d.unit[4].attribute_rank[1] = 3, d.unit[4].attribute_rank[2] = 1;
  CHECK(g.skill_base(s, 0, 4, k) == 66 * 3 * 2);
  // Hit chance: 100 - (100 - 90) * (1 + (200 / 100 - 1) / 2) = 85
  d.unit[0].hit = 90, d.unit[4].stat[Agi] = 200;
  CHECK(g.attack_hit(s, 0, 4) == 85);
  d.unit[4].evasion_up = true;
  CHECK(g.attack_hit(s, 0, 4) == 60);
  d.unit[0].ignores_evasion = true;
  CHECK(g.attack_hit(s, 0, 4) == 90);
  s.unit[4].state[1] = 1, s.unit[4].mask = 2;  // cannot act: always hit
  CHECK(g.attack_hit(s, 0, 4) == 100);
  s.unit[0].state[2] = 1, s.unit[0].mask = 4;
  CHECK(g.stat(s, 0, Atk) == 50);
  // Variance 4 of 30: adj = 12, so 30 + [0, 12] - 6, every value drawn
  Rng r{3};
  int seen[64] = {};
  for (int i = 0; i < 4000; ++i) { const int v = Game::vary(r, 30, 4); CHECK(v >= 24 && v <= 36); seen[v] += 1; }
  for (int v = 24; v <= 36; ++v) CHECK(seen[v] > 200);
  s.unit[4].defending = true;
  CHECK(g.defended(s, 4, 31) == 15);
  d.unit[4].strong_defense = true;
  CHECK(g.defended(s, 4, 31) == 7);
}

static void rules() {
  using namespace rpg2k;
  {  // Defending holds from the command on, even when the enemy is faster
    Database d = duel();
    d.unit[4].stat[Agi] = 900, d.unit[4].actions = {{Basic::Attack}};
    const Game g(d);
    for (int seed = 0; seed < 200; ++seed) {
      State s = g.start(seed);
      g.apply(s, make(Defend));
      CHECK(900 - s.unit[0].hp <= 18);  // at most (30 + 6) / 2
    }
  }
  {  // Charging doubles the next blow and forces it; states that hurt never kill
    Database d = duel();
    d.unit[4].actions = {{Basic::Charge}};
    const Game g(d);
    State s = g.start(1);
    g.apply(s, make(Defend)), g.apply(s, make(Attack, 0, 4));
    CHECK(s.unit[0].hp >= 900 - 72 && s.unit[0].hp <= 900 - 48);  // 60 + [0, 24] - 12
    d.unit[4].actions = {{Basic::Nothing}};
    s = g.start(1);
    s.unit[0].state[2] = 1, s.unit[0].mask = 4;
    for (int i = 0; i < 4; ++i) g.apply(s, make(Defend));
    CHECK(s.unit[0].alive() && s.unit[0].hp == 1);
  }
  {  // An enemy draws only actions rated within 9 of its best valid one
    Database d = duel();
    d.unit[4].actions = {{Basic::Defend, -1, 50}, {Basic::Attack, -1, 40}, {Basic::Escape, -1, 60, When::Turn, 0, 3}};
    const Game g(d);
    State s = g.start(9);
    g.apply(s, make(Defend)), g.apply(s, make(Defend));
    CHECK(s.unit[0].hp == 900 && s.unit[4].defending && !g.terminal(s));
    g.apply(s, make(Defend));  // turn 3: it runs, and the battle is won
    CHECK(s.result == Result::Victory);
  }
  {  // Death clears states; a skill sealed or out of SP is not offered; reviving brings the HP of the skill
    Database d = duel();
    d.party = 2, d.unit[1] = d.unit[0];
    Skill revive;
    revive.scope = Scope::Ally, revive.sp = 10, revive.power = 40, revive.magical = 1, revive.variance = 0, revive.hp_effect = false, revive.states = 1;
    d.skills = {revive}, d.unit[0].skills = {0};
    const Game g(d);
    State s = g.start(1);
    s.unit[1].hp = 0, s.unit[1].state[0] = 1, s.unit[1].mask = 1;
    State sealed = s;
    sealed.unit[0].state[3] = 1, sealed.unit[0].mask = 8;
    uint32_t a[kMaxActions];
    auto offered = [&](const State& x) { const int n = g.legal(x, a); return std::count(a, a + n, make(UseSkill, 0, 1)); };
    CHECK(offered(s) == 1 && offered(sealed) == 0);
    g.apply(s, make(UseSkill, 0, 1));
    CHECK(s.unit[1].alive() && s.unit[1].hp == 900 * 42 / 100 && s.unit[0].sp == 40);  // 40 + 97 / 40 percent
  }
  {  // A failed escape costs the party its turn and adds 10 points
    Database d = duel();
    d.unit[4].stat[Agi] = 150;  // 150 - 150 = 0 %
    const Game g(d);
    State s = g.start(1);
    CHECK(s.escape_chance == 0);
    g.apply(s, make(Escape));
    CHECK(s.escape_chance == 10 && s.turn == 1 && !g.terminal(s));
  }
}

static void rpg2k_whole() {
  using namespace rpg2k;
  const Database d = sample();
  const Game g(d);
  for (int seed = 0; seed < 1000; ++seed) {  // random legal play keeps the state sane, and a copy replays it exactly
    State s = g.start(seed), copy = s;
    Rng r{mix(seed, 1)}, again = r;
    for (; !g.terminal(s); ) {
      uint32_t a[kMaxActions];
      int n = g.legal(s, a);
      g.apply(s, a[r.range(0, n - 1)]);
      n = g.legal(copy, a);
      g.apply(copy, a[again.range(0, n - 1)]);
      for (int u = 0; u < kUnits; ++u) {
        const Unit& x = s.unit[u];
        CHECK(x.hp >= 0 && x.hp <= d.unit[u].hp && x.sp >= 0 && x.sp <= d.unit[u].sp);
        CHECK(!x.present || (x.hp == 0) == bool(x.state[0]));
        for (int i = 0; i < kStates; ++i) CHECK(bool(x.state[i]) == bool(x.mask >> i & 1));
      }
    }
    CHECK(s.rng.s == copy.rng.s && s.turn == copy.turn && s.result == copy.result);
  }
  // The search does not look at the real dice, and gives the same answer for the same seed.
  State s = g.start(3), other = s;
  other.rng.s = 12345;
  Mcts<Game> t(g), t2(g);
  CHECK(t.run(s, 200, 1) == t2.run(other, 200, 1));
  CHECK(flat_monte_carlo(g, s, 200, 1) == flat_monte_carlo(g, other, 200, 1));
}

struct Bandit {  // the search alone: three arms, the best one with the worst prior
  struct State { Rng rng; int8_t left = 2; float sum = 0; };
  int legal(const State&, uint32_t* a) const { for (int i = 0; i < 3; ++i) a[i] = i; return 3; }
  void apply(State& s, uint32_t a) const { static const double p[] = {0.4, 0.5, 0.7}; s.sum += s.rng.chance(p[a]) * 0.5f, s.left -= 1; }
  bool terminal(const State& s) const { return !s.left; }
  double value(const State& s) const { return s.sum; }
  uint32_t rollout(const State&, Rng& r) const { return r.range(0, 2); }
  void priors(const State&, const uint32_t*, int, double* p) const { p[0] = 0.6, p[1] = 0.3, p[2] = 0.1; }
};

static void search() {
  const Bandit g;
  int flat = 0, tree = 0;
  Mcts<Bandit> t(g);
  for (int i = 0; i < 100; ++i) flat += flat_monte_carlo(g, {}, 3000, i) == 2, tree += t.run({}, 3000, i) == 2;
  CHECK(flat >= 95);
  CHECK(tree >= 95);
}

static double win(const nightreign::Party& p, const nightreign::Loadout& l, int n = 3000) {
  using namespace nightreign;
  static const Enemy e = gladius();
  const Fight f(p, e, l);
  std::vector<char> w(n);
  parallel(n, [&](int i) { w[i] = f.run(mix(1, i)).won; });
  return double(std::count(w.begin(), w.end(), 1)) / n;
}

static void fights() {
  using namespace nightreign;
  int sum = 0;
  for (int r : kRunes) sum += r;
  CHECK(sum == 513116);
  Party p;
  const double base = win(p, {12, 2, 6, false});
  CHECK(base > 0.02 && base < 0.98);
  CHECK(win(p, {15, 2, 6, false}) > base);
  CHECK(win(p, {12, 3, 6, false}) > base);
  CHECK(win(p, {12, 2, 6, true}) > base);
  CHECK(win(p, {12, 2, 8, false}) > win(p, {12, 2, 2, false}));
  Party good = p, bad = p, alone = p;
  good.skill = kExpert, bad.skill = kNovice, alone.size = 1;
  CHECK(win(good, {12, 2, 6, false}) > base && win(bad, {12, 2, 6, false}) < base && win(alone, {12, 2, 6, false}) < base);
  Party perfect = alone;  // every roll of a player who never errs and is never greedy must be possible, combos too
  perfect.skill = {"perfect", 100, 2.0, 0.0};
  CHECK(win(perfect, {1, 0, 0, false}, 200) == 1);
  const Enemy e = gladius();
  const Fight f(p, e, {12, 2, 6, false});
  const Outcome a = f.run(5), b = f.run(5);
  CHECK(a.ms == b.ms && a.won == b.won && a.downs == b.downs && a.deaths == 0);  // no timer at a night boss
}

static void expeditions() {
  using namespace nightreign;
  const FightTable t(Party{}, 7, 16);
  for (int seed = 0; seed < 300; ++seed) {
    const Map m = random_map(seed);
    const Expedition g(m, t);
    Run r = g.start(seed);
    Rng rng{mix(seed, 1)};
    int steps = 0;
    while (!g.terminal(r)) {
      uint32_t a[kMaxActions];
      const int n = g.legal(r, a), day = r.day;
      const float clock = r.clock;
      const uint32_t pick = seed % 2 ? g.rollout(r, rng) : a[rng.range(0, n - 1)];
      g.apply(r, pick);
      CHECK(r.over || r.day > day || r.clock > clock);
      CHECK(r.l.level >= 1 && r.l.level <= kMaxLevel && r.flasks >= 0 && r.flasks <= r.l.flasks && r.runes >= 0 && (r.over || r.clock < kDay));
      if (++steps > 1000) { CHECK(!"an expedition ends"); break; }
    }
    CHECK(r.result >= 0 && r.result <= 1);
  }
}

int main() {
  formulas(), rules(), rpg2k_whole(), search(), fights(), expeditions();
  if (failed) return std::printf("%d checks failed\n", failed), 1;
  std::printf("ok    battlesim\n");
}
