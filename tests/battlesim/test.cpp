// Checks of tools/battlesim: hand-computed RPG Maker 2000 formulas and rules, the fight and expedition models, and the search.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>

#include "../../tools/battlesim/nightreign.hpp"
#include "../../tools/battlesim/rpg2k_ldb.hpp"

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

// A database written here, as the editor would: chunks of a number, a size and bytes; a zero ends a record.
static std::string num(uint32_t v) {
  std::string s(1, char(v & 127));
  while (v >>= 7) s.insert(s.begin(), char((v & 127) | 128));
  return s;
}
using Fields = std::vector<std::pair<int, std::string>>;
static std::string record(const Fields& f, bool end = true) {
  std::string s;
  for (const auto& [id, v] : f) s += num(id) + num(v.size()) + v;
  return end ? s + '\0' : s;
}
static std::string rows(const std::vector<std::string>& r) {
  std::string s = num(r.size());
  for (size_t i = 0; i < r.size(); ++i) s += num(i + 1) + r[i];
  return s;
}
static std::string words(const std::vector<int>& v) {
  std::string s;
  for (int x : v) s += char(x & 255), s += char(x >> 8 & 255);
  return s;
}

static void project() {
  using namespace rpg2k;
  const std::string dir = (std::filesystem::temp_directory_path() / ("battlesim-" + std::to_string(std::random_device{}()))).string();
  std::filesystem::create_directory(dir);
  const auto write = [&](const char* name, const std::string& s) { std::ofstream(dir + "/" + name, std::ios::binary).write(s.data(), s.size()); };
  const std::string actor = record({{1, "Al"}, {7, num(2)}, {10, num(20)}, {31, words({100, 200, 300, 10, 20, 30, 50, 60, 70, 40, 41, 42, 30, 31, 32, 25, 26, 27})},
      {51, words({1, 0, 0, 0, 0})}, {63, rows({record({{1, num(1)}, {2, num(1)}}), record({{1, num(3)}, {2, num(2)}})})}, {72, std::string("\2\1", 2)}, {74, std::string("\2\4", 2)}});
  const std::string db = num(11) + "LcfDataBase" + record({
      {11, rows({actor})},
      {12, rows({record({{1, "Cut"}, {11, num(5)}, {21, num(6)}, {22, num(0)}, {24, num(15)}, {31, num(1)}, {44, std::string("\0\1", 2)}}),
                 record({{1, "Late"}, {31, num(1)}}), record({{1, "Warp"}, {8, num(1)}})})},
      {13, rows({record({{1, "Stick"}, {3, num(1)}, {5, num(1)}, {11, num(5)}}),
                 record({{1, "Sword"}, {3, num(1)}, {5, num(90)}, {11, num(30)}, {14, num(uint32_t(-4))}, {17, num(80)}, {66, std::string("\1", 1)}}),
                 record({{1, "Cheat"}, {3, num(1)}, {5, num(1)}, {11, num(500)}}),
                 record({{1, "Robe"}, {3, num(3)}, {5, num(50)}, {12, num(9)}, {64, std::string("\0\1", 2)}, {66, std::string("\0\1", 2)}, {67, num(75)}}),
                 record({{1, "Herb"}, {3, num(6)}, {5, num(8)}, {33, num(60)}})})},
      {14, rows({record({{1, "\x83\x6f\x83\x62\x83\x67"}, {4, num(70)}, {6, num(33)}, {26, num(1)}, {42, rows({record({}), record({{1, num(1)}, {3, num(1)}, {5, num(4)}, {6, num(0)}, {7, num(50)}, {13, num(60)}}),
                 record({{1, num(1)}, {3, num(3)}}), record({{1, num(2)}, {4, num(1)}})})}})})},
      {15, rows({record({{1, "Pair"}, {2, rows({record({}), record({{4, num(1)}})})}}), record({{1, "Nobody"}})})},
      {17, rows({record({}), record({{2, num(1)}, {11, num(250)}})})},
      {18, rows({record({{1, "Dead"}, {4, num(100)}, {5, num(1)}}), record({{1, "Ill"}, {30, num(0)}, {32, num(1)}, {61, num(7)}})})}});
  write("RPG_RT.ldb", db);
  // a shop that sells everything but the cheat
  const std::string shop = num(10720) + num(0) + num(0) + num(8) + num(0) + num(0) + num(0) + num(0) + num(1) + num(2) + num(4) + num(5) + std::string(4, '\0');
  write("Map0001.lmu", num(10) + "LcfMapUnit" + record({{81, rows({record({{5, rows({record({{52, shop}})})}})})}}));
  {
    const Project p(dir);
    CHECK(p.goods() == 4 && p.troops() == std::vector<int>{1});
    Project::Options o;
    o.actors = {1};
    const Project::Battle b = p.battle(1, o);  // level 2, a stick
    const UnitDef &a = b.db.unit[0], &e = b.db.unit[kParty];
    CHECK(a.name == "Al" && a.hp == 200 && a.sp == 20 && a.stat[Atk] == 65 && a.stat[Def] == 41 && a.stat[Spi] == 31 && a.stat[Agi] == 26);
    CHECK(a.hit == 90 && a.crit_permille == 50 && a.state_rank[1] == 1 && a.attribute_rank[1] == 4 && a.attribute_rank[2] == 2);
    CHECK(a.skills.size() == 1 && b.db.skills[a.skills[0]].name == "Cut" && b.db.skills[a.skills[0]].physical == 6 && b.db.skills[a.skills[0]].attributes == 2);
    CHECK(b.db.enemies == 1 && e.name == "\u30d0\u30c3\u30c8" && e.hp == 70 && e.stat[Atk] == 33 && e.stat[Def] == 10 && e.hit == 70 && e.crit_permille == 0);
    CHECK(e.actions.size() == 2 && e.actions[1].skill >= 0 && e.actions[1].when == When::Hp && e.actions[1].b == 50 && e.actions[1].rating == 60);
    CHECK(b.db.attributes[1].magical && b.db.attributes[1].rate[0] == 250 && b.db.states[1].halves == 1 << Def && b.db.states[1].hp_lose_pct == 7);
    CHECK(b.notes.size() == 3 && b.db.items.empty());  // the hidden enemy, the travel skill, the transformation
    o.level = 3, o.gear = 100;
    const Project::Battle rich = p.battle(1, o);
    const UnitDef& r = rich.db.unit[0];
    CHECK(rich.equipment[0] == "Sword, Robe" && r.stat[Atk] == 100 && r.stat[Def] == 51 && r.stat[Agi] == 23 && r.hit == 80 && r.weapon_attributes == 1);
    CHECK(r.state_guard[1] == 75 && r.attribute_rank[1] == 4 && r.skills.size() == 2);
    CHECK(rich.db.items.size() == 1 && rich.db.items[0].hp == 60 && rich.db.item_count[0] == 3);
    const Game g(rich.db);
    Rng rng{1};
    State s = g.start(1);
    while (!g.terminal(s)) g.apply(s, g.rollout(s, rng));
    CHECK(s.result == Result::Victory);
  }
  // A damaged file is an error, never a crash.
  int refused = 0;
  for (size_t n = 0; n < db.size(); n += 7) {
    std::string bad = n % 2 ? db.substr(0, n) : db;
    if (!(n % 2)) bad[n] = char(bad[n] ^ 0x85);
    write("RPG_RT.ldb", bad);
    Project::Options o;
    o.actors = {1};
    try { const Project p(dir); p.battle(1, o); } catch (const std::exception&) { ++refused; }
  }
  CHECK(refused > 0);
  std::filesystem::remove_all(dir);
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
  CHECK(sum == 513115);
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
  // The wiki's rules: Sixth Sense, the lone player's one revival a night, and the weak point make a difference
  Party plain = alone;
  plain.who[0].sixth_sense = false;
  CHECK(win(alone, {15, 3, 8, true}) > win(plain, {15, 3, 8, true}));
  Enemy day = e;
  day.night = false;
  int up = 0, down = 0;
  for (int i = 0; i < 2000; ++i) up += Fight(alone, e, {15, 3, 8, true}).run(i).won, down += Fight(alone, day, {15, 3, 8, true}).run(i).won;
  CHECK(up > down);
  Party blunt = p;
  for (Character& c : blunt.who) c.mark = 1;
  CHECK(win(blunt, {12, 2, 6, false}) < base);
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
      const int n = g.legal(r, a), day = r.day, level = r.l.level;
      const bool fallen = r.fallen;
      const float clock = r.clock;
      const uint32_t pick = seed % 2 ? g.rollout(r, rng) : a[rng.range(0, n - 1)];
      g.apply(r, pick);
      CHECK(r.over || r.day > day || r.clock > clock);
      CHECK(r.l.level >= 1 && r.l.level <= kMaxLevel && r.flasks >= 0 && r.flasks <= r.l.flasks && r.runes >= 0 && (r.over || r.clock < kDay));
      if (r.l.level < level) CHECK(level - r.l.level == 1 && !fallen && r.fallen);  // never a second level
      if (++steps > 1000) { CHECK(!"an expedition ends"); break; }
    }
    CHECK(r.result >= 0 && r.result <= 1);
  }
}

int main() {
  formulas(), rules(), rpg2k_whole(), project(), search(), fights(), expeditions();
  if (failed) return std::printf("%d checks failed\n", failed), 1;
  std::printf("ok    battlesim\n");
}
