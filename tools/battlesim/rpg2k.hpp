// RPG Maker 2000's default (front view, turn based) battle system as a playout model (search.hpp, README.md).
//
// The rules follow RPG_RT as EasyRPG Player documents them (src/algo.cpp, enemyai.cpp, scene_battle_rpg2k.cpp at 49822362),
// written anew. Not modelled: battle events, enemy transformation and hidden enemies, attribute rank shifts, switch skills, first
// strike, teleport. All integer divisions truncate, as there; the order of operations matters.
#pragma once
#include <algorithm>
#include <cassert>
#include <string>
#include <vector>

#include "search.hpp"

namespace battlesim::rpg2k {

constexpr int kParty = 4, kEnemies = 8, kUnits = kParty + kEnemies;  // units 0..3 are the party, 4..11 the troop
constexpr int kStates = 32, kItems = 8;                               // state 0 is death ("Knocked out"), as ID 1 in the editor
constexpr int kAttributes = 64;
constexpr int kMaxDamage = 999, kMaxStat = 9999, kMaxTurns = 100;

enum Stat { Atk, Def, Spi, Agi };
enum class Scope : uint8_t { Enemy, Enemies, Self, Ally, Party };
enum class Restriction : uint8_t { None, DoNothing, AttackEnemy, AttackAlly };

struct Attribute { bool magical = false; int rate[5] = {300, 200, 100, 50, 0}; };  // ranks A..E, percent

struct StateDef {
  std::string name;
  int priority = 50;
  Restriction restriction = Restriction::None;
  int hold_turns = 0, auto_release = 0, release_by_damage = 0;  // percent
  int hit_ratio = 100;                                          // reduce_hit_ratio
  int hp_lose = 0, hp_lose_pct = 0, sp_lose = 0, sp_lose_pct = 0;
  int halves = 0, doubles = 0;                                  // bit per Stat
  int seal_physical = 99, seal_magical = 99;                    // no skill with at least this physical / magical rate
  int rate[5] = {100, 80, 60, 30, 0};
};

struct Skill {
  std::string name;
  Scope scope = Scope::Enemy;
  int sp = 0, power = 0, physical = 0, magical = 0, variance = 4, hit = 100;
  bool physical_miss = false;  // failure message 3: evaded like a normal attack
  bool hp_effect = true, sp_effect = false, absorb = false, ignore_defense = false;
  int stats = 0;               // bit per Stat raised or lowered
  uint64_t attributes = 0;
  uint32_t states = 0;
};

struct Item { std::string name; int hp = 0, hp_pct = 0, sp = 0, sp_pct = 0; uint32_t cures = 0; bool ko_only = false; bool all = false; };

enum class Basic : uint8_t { Attack, DualAttack, Defend, Observe, Charge, SelfDestruct, Escape, Nothing };
enum class When : uint8_t { Always, Turn, Enemies, Hp, Sp };
struct EnemyAction { Basic basic = Basic::Attack; int skill = -1; int rating = 50; When when = When::Always; int a = 0, b = 0; };

struct UnitDef {
  std::string name;
  int hp = 1, sp = 0, stat[4] = {1, 1, 1, 1};
  int hit = 90, crit_permille = 33;
  uint8_t attribute_rank[kAttributes], state_rank[kStates];  // 0 is A; C unless set
  uint8_t state_guard[kStates] = {};                         // percent that armour takes off the chance of a state
  std::vector<int> skills;
  // equipment
  uint64_t weapon_attributes = 0;
  uint32_t weapon_states = 0;
  int weapon_state_chance = 0;
  bool dual_attack = false, attack_all = false, preemptive = false, ignores_evasion = false;
  bool evasion_up = false, prevents_critical = false, strong_defense = false, half_sp = false;
  std::vector<EnemyAction> actions;  // enemies
  UnitDef() { std::fill_n(attribute_rank, kAttributes, 2), std::fill_n(state_rank, kStates, 2); }
};

struct Database {
  std::vector<Attribute> attributes;
  std::vector<StateDef> states;
  std::vector<Skill> skills;
  std::vector<Item> items;
  UnitDef unit[kUnits];
  int party = 0, enemies = 0;
  int item_count[kItems] = {};
  bool allow_escape = true;
};

// Action codes: kind | id << 4 | target << 12
enum Kind : uint32_t { None, Attack, UseSkill, UseItem, Defend, Escape, Charge, SelfDestruct, Idle, Dual };
constexpr uint32_t make(Kind k, int id = 0, int target = 0) { return k | uint32_t(id) << 4 | uint32_t(target) << 12; }
constexpr Kind kind_of(uint32_t a) { return Kind(a & 15); }
constexpr int id_of(uint32_t a) { return a >> 4 & 255; }
constexpr int target_of(uint32_t a) { return a >> 12 & 15; }

struct Unit {
  int16_t hp = 0, sp = 0, mod[4] = {};
  uint8_t state[kStates] = {};  // 0, or turns held + 1
  uint32_t mask = 0;            // bit per held state
  bool present = false, defending = false, charged = false;
  bool alive() const { return present && !state[0]; }
};

enum class Result : uint8_t { Running, Victory, Defeat, Escaped, TimeUp };

struct State {
  Rng rng;
  Unit unit[kUnits];
  uint32_t command[kUnits] = {};
  uint8_t items[kItems] = {};
  uint8_t cursor = 0;  // the party member whose command is asked for
  int16_t turn = 0, escape_chance = 0;
  Result result = Result::Running;
};

inline bool is_party(int u) { return u < kParty; }

class Game {
 public:
  using State = rpg2k::State;
  explicit Game(const Database& db, double playout_noise = 0.03) : db(db), noise(playout_noise) {}
  const Database& db;
  double noise;

  State start(uint64_t seed) const {
    State s;
    s.rng.seed(seed);
    long agi[2] = {0, 0};
    for (int u = 0; u < kUnits; ++u) {
      if (u >= (is_party(u) ? db.party : kParty + db.enemies)) continue;
      s.unit[u].present = true;
      s.unit[u].hp = db.unit[u].hp;
      s.unit[u].sp = db.unit[u].sp;
      agi[is_party(u)] += db.unit[u].stat[Agi];
    }
    std::copy(db.item_count, db.item_count + kItems, s.items);
    const double enemy = double(agi[0] / db.enemies), party = double(agi[1] / db.party);
    s.escape_chance = std::clamp(150 - int(std::lround(100.0 * enemy / party)), 0, 100);
    advance(s);
    return s;
  }

  bool terminal(const State& s) const { return s.result != Result::Running; }

  // Any win beats any escape, and any escape any defeat; within a win, what the party has left counts.
  double value(const State& s) const {
    if (s.result == Result::Escaped) return 0.3;
    if (s.result == Result::Victory) {
      double left = 0;
      for (int u = 0; u < db.party; ++u) {
        const UnitDef& d = db.unit[u];
        left += 0.7 * s.unit[u].hp / d.hp + (d.sp ? 0.3 * s.unit[u].sp / d.sp : 0.3);
      }
      return 0.6 + 0.4 * left / db.party;
    }
    double hp = 0, max = 0;
    for (int u = kParty; u < kParty + db.enemies; ++u) hp += s.unit[u].hp, max += db.unit[u].hp;
    return 0.25 * (1 - hp / max);
  }

  int legal(const State& s, uint32_t* out) const {
    int n = 0;
    const int me = s.cursor;
    auto add = [&](uint32_t a) { assert(n < kMaxActions); out[n++] = a; };
    each(s, false, [&](int t) { add(make(Attack, 0, t)); });
    for (int id : db.unit[me].skills) {
      if (!skill_usable(s, me, id)) continue;
      const Skill& k = db.skills[id];
      if (k.scope == Scope::Enemy) each(s, false, [&](int t) { add(make(UseSkill, id, t)); });
      else if (k.scope == Scope::Ally) { for (int t = 0; t < db.party; ++t) if (useful(s, k, t)) add(make(UseSkill, id, t)); }
      else if (k.scope == Scope::Enemies) add(make(UseSkill, id, 0));
      else {
        bool any = k.scope == Scope::Self && useful(s, k, me);
        if (k.scope == Scope::Party) for (int t = 0; t < db.party; ++t) any |= useful(s, k, t);
        if (any) add(make(UseSkill, id, me));
      }
    }
    for (int i = 0; i < int(db.items.size()); ++i) {
      int asked = 0;  // copies that earlier members already chose this turn
      for (int u = 0; u < me; ++u) asked += kind_of(s.command[u]) == UseItem && id_of(s.command[u]) == i;
      if (s.items[i] <= asked) continue;
      const Item& it = db.items[i];
      for (int t = 0; t < db.party; ++t)
        if (item_useful(s, it, t)) { add(make(UseItem, i, t)); if (it.all) break; }
    }
    add(make(Defend));
    if (db.allow_escape && me == first_controllable(s)) add(make(Escape));  // the party command, before any member's
    return n;
  }

  void apply(State& s, uint32_t action) const {
    assert(!terminal(s));
    if (kind_of(action) == Escape) {
      if (s.rng.percent(s.escape_chance)) { s.result = Result::Escaped; return; }
      s.escape_chance += 10;
      for (int u = 0; u < kParty; ++u) s.command[u] = 0;
      resolve(s, false);
      s.cursor = 0;
    } else {
      s.command[s.cursor] = action;
      s.unit[s.cursor].defending = kind_of(action) == Defend;  // from the command on, not from the member's place in the order
      s.cursor += 1;
    }
    advance(s);
  }

  // Playouts: softmax over a rough worth of each action. Greedy (no noise) is the baseline player. The noise must stay small:
  // with much of it (0.25) the search judges each action by how a careless player goes on, and loses to the greedy rule.
  uint32_t rollout(const State& s, Rng& rng) const { return choose(s, rng, noise); }
  uint32_t greedy(const State& s, Rng& rng) const { return choose(s, rng, 0); }

  // The formulas, public for the tests.
  int stat(const State& s, int u, Stat k) const {
    int v = std::clamp(db.unit[u].stat[k] + s.unit[u].mod[k], 1, kMaxStat);
    if (!s.unit[u].mask) return v;
    bool half = false, twice = false;
    held(s.unit[u], [&](int i) { half |= db.states[i].halves >> k & 1; twice |= db.states[i].doubles >> k & 1; });
    if (half != twice) v = twice ? v * 2 : std::max(1, v / 2);
    return v;
  }

  Restriction restriction(const Unit& u) const {
    Restriction r = Restriction::None;
    held(u, [&](int i) {
      const Restriction x = db.states[i].restriction;
      if (r == Restriction::DoNothing || x == Restriction::None) return;
      if (x == Restriction::DoNothing || x == Restriction::AttackEnemy || r == Restriction::None) r = x;
    });
    return u.state[0] ? Restriction::DoNothing : r;
  }

  int attack_hit(const State& s, int a, int t) const { return physical_hit(s, a, t, db.unit[a].hit); }

  int skill_hit(const State& s, int a, int t, const Skill& k) const {
    return k.physical_miss && offensive(k) ? physical_hit(s, a, t, k.hit) : k.hit;
  }

  int attack_base(const State& s, int a, int t, bool critical = false, bool charged = false) const {
    int d = std::max(0, stat(s, a, Atk) / 2 - stat(s, t, Def) / 4);
    d = attributes(d, t, db.unit[a].weapon_attributes);
    return critical ? d * 3 : charged ? d * 2 : d;
  }

  int skill_base(const State& s, int a, int t, const Skill& k) const {
    int e = k.power + k.physical * stat(s, a, Atk) / 20 + k.magical * stat(s, a, Spi) / 40;
    if (offensive(k) && !k.ignore_defense) e -= k.physical * stat(s, t, Def) / 40, e -= k.magical * stat(s, t, Spi) / 80;
    return attributes(std::max(0, e), t, k.attributes);
  }

  static int vary(Rng& rng, int base, int variance) {
    if (variance <= 0 || base <= 0) return base;
    const int adj = std::max(1, variance * base / 10);
    return base + rng.range(0, adj) - adj / 2;
  }

  int defended(const State& s, int t, int d) const {
    if (s.unit[t].defending) d /= db.unit[t].strong_defense ? 4 : 2;
    return d;
  }

  int skill_cost(int u, const Skill& k) const { return db.unit[u].half_sp ? (k.sp + 1) / 2 : k.sp; }

  static bool offensive(const Skill& k) { return k.scope == Scope::Enemy || k.scope == Scope::Enemies; }

 private:
  template <class F> void held(const Unit& u, F f) const {
    for (unsigned m = u.mask; m; m &= m - 1) f(__builtin_ctz(m));
  }
  template <class F> void each(const State& s, bool party, F f) const {
    const int from = party ? 0 : kParty, to = party ? db.party : kParty + db.enemies;
    for (int u = from; u < to; ++u) if (s.unit[u].alive()) f(u);
  }
  int random_alive(State& s, bool party) const {
    int list[kEnemies], n = 0;
    each(s, party, [&](int u) { list[n++] = u; });
    return n ? list[s.rng.range(0, n - 1)] : -1;
  }
  int first_controllable(const State& s) const {
    for (int u = 0; u < db.party; ++u) if (s.unit[u].alive() && restriction(s.unit[u]) == Restriction::None) return u;
    return -1;
  }

  int physical_hit(const State& s, int a, int t, int hit) const {
    if (restriction(s.unit[t]) == Restriction::DoNothing) return 100;
    int ratio = 100;
    held(s.unit[a], [&](int i) { ratio = std::min(ratio, db.states[i].hit_ratio); });
    hit = hit * ratio / 100;
    if (db.unit[a].ignores_evasion) return hit;
    const float from = stat(s, a, Agi), to = stat(s, t, Agi);
    hit = int(100 - (100 - hit) * (1.0f + (to / from - 1.0f) / 2.0f));
    return db.unit[t].evasion_up ? hit - 25 : hit;
  }

  // The best physical and the best magical attribute multiply.
  int attributes(int effect, int t, uint64_t set) const {
    int physical = -1, magical = -1;
    for (; set; set &= set - 1) {
      const int i = __builtin_ctzll(set);
      const Attribute& a = db.attributes[i];
      int& best = a.magical ? magical : physical;
      best = std::max(best, a.rate[db.unit[t].attribute_rank[i]]);
    }
    if (physical >= 0) effect = physical * effect / 100;
    if (magical >= 0) effect = magical * effect / 100;
    return effect;
  }

  bool skill_usable(const State& s, int u, int id) const {
    const Skill& k = db.skills[id];
    bool ok = skill_cost(u, k) <= s.unit[u].sp;
    held(s.unit[u], [&](int i) { ok &= k.physical < db.states[i].seal_physical && k.magical < db.states[i].seal_magical; });
    return ok;
  }
  bool skill_reaches(const State& s, const Skill& k, int t) const {
    return s.unit[t].present && (!s.unit[t].state[0] || (!offensive(k) && (k.states & 1)));
  }
  bool useful(const State& s, const Skill& k, int t) const {  // prunes wasted support skills from the search
    const Unit& u = s.unit[t];
    if (!skill_reaches(s, k, t)) return false;
    if (u.state[0]) return true;
    if (k.stats || (k.hp_effect && u.hp < db.unit[t].hp) || (k.sp_effect && u.sp < db.unit[t].sp)) return true;
    for (int i = 1; i < int(db.states.size()); ++i) if (u.state[i] && (k.states >> i & 1)) return true;
    return false;
  }
  bool item_useful(const State& s, const Item& it, int t) const {
    const Unit& u = s.unit[t];
    if (u.state[0]) return it.cures & 1;
    if (it.ko_only) return false;
    bool ok = ((it.hp || it.hp_pct) && u.hp < db.unit[t].hp) || ((it.sp || it.sp_pct) && u.sp < db.unit[t].sp);
    held(u, [&](int i) { ok |= it.cures >> i & 1; });
    return ok;
  }

  // --- changes to a unit ---

  void add_state(State& s, int t, int i) const {
    Unit& u = s.unit[t];
    u.state[i] = 1;
    u.mask |= 1u << i;
    if (i == 0) {
      u.mask = 1;
      u.hp = 0;
      std::fill(u.mod, u.mod + 4, 0);
      std::fill(u.state + 1, u.state + kStates, 0);
      u.defending = u.charged = false;
      s.command[t] = None;
      return;
    }
    int top = 0;
    held(u, [&](int j) { top = std::max(top, db.states[j].priority); });
    held(u, [&](int j) { if (db.states[j].priority <= top - 10) u.state[j] = 0, u.mask &= ~(1u << j); });
    if (restriction(u) != Restriction::None) u.defending = u.charged = false, s.command[t] = None;
    if (kind_of(s.command[t]) == UseSkill && !skill_usable(s, t, id_of(s.command[t]))) u.charged = false, s.command[t] = None;
  }
  void remove_state(State& s, int t, int i) const {
    Unit& u = s.unit[t];
    const Restriction before = restriction(u);
    u.state[i] = 0;
    u.mask &= ~(1u << i);
    if (i == 0) u.hp = 1;
    if (restriction(u) != before) s.command[t] = None;
  }
  int change_hp(State& s, int t, int by, bool lethal) const {
    Unit& u = s.unit[t];
    if (u.state[0]) return 0;
    const int was = u.hp, now = std::clamp(was + by, lethal ? 0 : 1, db.unit[t].hp);
    u.hp = now;
    if (now == 0) add_state(s, t, 0);
    return now - was;
  }
  int change_sp(State& s, int t, int by) const {
    Unit& u = s.unit[t];
    const int was = u.sp;
    u.sp = std::clamp(was + by, 0, db.unit[t].sp);
    return u.sp - was;
  }
  void shake_states(State& s, int t, int physical) const {  // states healed by a physical hit
    if (physical <= 0) return;
    held(s.unit[t], [&](int i) {
      const int p = db.states[i].release_by_damage * physical / 100;
      if (i && p > 0 && s.rng.percent(p)) remove_state(s, t, i);
    });
  }
  int state_chance(int t, int i) const { return db.states[i].rate[db.unit[t].state_rank[i]] * (100 - db.unit[t].state_guard[i]) / 100; }

  // --- a turn ---

  // Asks no command of members who cannot take one; plays turns until a member can, or the battle ends.
  void advance(State& s) const {
    while (!terminal(s)) {
      for (; s.cursor < db.party; ++s.cursor) {
        const Unit& u = s.unit[s.cursor];
        if (!u.alive()) { s.command[s.cursor] = None; continue; }
        const Restriction r = restriction(u);
        if (r == Restriction::None) return;
        s.unit[s.cursor].defending = false;
        const int t = r == Restriction::DoNothing ? -1 : random_alive(s, r == Restriction::AttackAlly);
        s.command[s.cursor] = t < 0 ? uint32_t(None) : make(Attack, 0, t);
      }
      resolve(s, true);
      s.cursor = 0;
    }
  }

  void resolve(State& s, bool party_acts) const {
    s.turn += 1;
    each(s, false, [&](int u) { s.command[u] = enemy_command(s, u); s.unit[u].defending = kind_of(s.command[u]) == Defend; });
    int order[kUnits], speed[kUnits], n = 0;
    for (int u = party_acts ? 0 : kParty; u < kUnits; ++u) {
      if (!s.unit[u].alive()) continue;
      const int agi = stat(s, u, Agi);
      int v = agi + s.rng.range(0, agi / 4 + 3);
      if (kind_of(s.command[u]) == Attack && db.unit[u].preemptive) v += 9999;
      int at = n++;
      for (; at > 0 && speed[at - 1] < v; --at) speed[at] = speed[at - 1], order[at] = order[at - 1];
      speed[at] = v, order[at] = u;
    }
    for (int i = 0; i < n && !terminal(s); ++i) {
      const int u = order[i];
      if (!s.unit[u].alive()) continue;
      pass_states(s, u);
      act(s, u);
      check_end(s);
    }
    if (!terminal(s) && s.turn >= kMaxTurns) s.result = Result::TimeUp;
  }

  void check_end(State& s) const {
    bool side[2] = {false, false};
    for (int u = 0; u < kUnits; ++u) side[is_party(u)] |= s.unit[u].alive();
    if (!side[1]) s.result = Result::Defeat;
    else if (!side[0]) s.result = Result::Victory;
  }

  void pass_states(State& s, int u) const {  // before each unit's own action
    held(s.unit[u], [&](int i) {
      if (s.unit[u].state[i] > db.states[i].hold_turns && s.rng.percent(db.states[i].auto_release)) remove_state(s, u, i);
      else if (s.unit[u].state[i] < 255) s.unit[u].state[i] += 1;
    });
    held(s.unit[u], [&](int i) {
      const StateDef& d = db.states[i];
      const int hp = d.hp_lose + db.unit[u].hp * d.hp_lose_pct / 100, sp = d.sp_lose + db.unit[u].sp * d.sp_lose_pct / 100;
      if (hp) change_hp(s, u, -hp, false);  // never kills
      if (sp) change_sp(s, u, -sp);
    });
  }

  // The chosen target, or the next one of its side when it has fallen.
  int retarget(const State& s, int t) const {
    const int from = is_party(t) ? 0 : kParty, n = is_party(t) ? db.party : db.enemies;
    for (int i = 0; i < n; ++i) {
      const int x = from + (t - from + i) % n;
      if (s.unit[x].alive()) return x;
    }
    return -1;
  }

  void act(State& s, int u) const {
    const uint32_t a = s.command[u];
    if (kind_of(a) == None) return;
    const bool charged = s.unit[u].charged;
    s.unit[u].charged = false;
    switch (kind_of(a)) {
      case Attack: case Dual: {
        const UnitDef& d = db.unit[u];
        const int hits = kind_of(a) == Dual || d.dual_attack ? 2 : 1;
        if (d.attack_all) {
          each(s, is_party(target_of(a)), [&](int t) { for (int i = 0; i < hits && s.unit[t].alive(); ++i) strike(s, u, t, charged); });
        } else if (const int t = retarget(s, target_of(a)); t >= 0) {
          for (int i = 0; i < hits && s.unit[t].alive(); ++i) strike(s, u, t, charged);
        }
        break;
      }
      case UseSkill: use_skill(s, u, db.skills[id_of(a)], id_of(a), target_of(a)); break;
      case UseItem: {
        const Item& it = db.items[id_of(a)];
        if (!s.items[id_of(a)]) break;
        s.items[id_of(a)] -= 1;
        if (it.all) { for (int t = 0; t < db.party; ++t) use_item(s, it, t); }
        else use_item(s, it, target_of(a));
        break;
      }
      case Charge: s.unit[u].charged = true; break;
      case SelfDestruct:
        each(s, !is_party(u), [&](int t) {
          const int d = vary(s.rng, std::max(0, stat(s, u, Atk) - stat(s, t, Def) / 2), 4);
          change_hp(s, t, -std::min(defended(s, t, d), kMaxDamage), true);
          if (s.unit[t].alive()) shake_states(s, t, 100);
        });
        s.unit[u].present = false, s.unit[u].hp = 0;
        break;
      case Escape: s.unit[u].present = false, s.unit[u].hp = 0; break;  // an enemy runs
      default: break;
    }
  }

  void strike(State& s, int a, int t, bool charged) const {
    if (!s.rng.percent(attack_hit(s, a, t))) return;
    const bool critical = is_party(a) != is_party(t) && !db.unit[t].prevents_critical && s.rng.range(0, 999) < db.unit[a].crit_permille;
    const int d = defended(s, t, vary(s.rng, attack_base(s, a, t, critical, charged), 4));
    change_hp(s, t, -std::min(d, kMaxDamage), true);
    if (!s.unit[t].alive()) return;
    shake_states(s, t, 100);
    for (uint32_t m = db.unit[a].weapon_states; m; m &= m - 1)
      if (const int i = __builtin_ctz(m); !s.unit[t].state[i] && s.rng.percent(db.unit[a].weapon_state_chance * state_chance(t, i) / 100))
        add_state(s, t, i);
  }

  void use_skill(State& s, int u, const Skill& k, int id, int target) const {
    if (!skill_usable(s, u, id)) return;
    change_sp(s, u, -skill_cost(u, k));
    if (k.scope == Scope::Self) { skill_on(s, u, u, k); return; }
    if (k.scope == Scope::Enemies || k.scope == Scope::Party) {
      const bool party = is_party(u) == (k.scope == Scope::Party);
      for (int t = party ? 0 : kParty; t < (party ? db.party : kParty + db.enemies); ++t) if (skill_reaches(s, k, t)) skill_on(s, u, t, k);
      return;
    }
    if (!skill_reaches(s, k, target)) target = retarget(s, target);
    if (target >= 0) skill_on(s, u, target, k);
  }

  void skill_on(State& s, int a, int t, const Skill& k) const {
    const bool harm = offensive(k), dead = s.unit[t].state[0];
    const int hit = skill_hit(s, a, t, k);
    const int effect = std::min(vary(s.rng, skill_base(s, a, t, k), k.variance), kMaxDamage);
    if (dead) {  // skill_reaches: it cures death
      if (!s.rng.percent(hit)) return;
      remove_state(s, t, 0);
      if (effect > 0) change_hp(s, t, (k.hp_effect ? effect : db.unit[t].hp * effect / 100) - 1, false);
      return;
    }
    bool worked = false;
    if (k.hp_effect && s.rng.percent(hit)) {
      if (!harm) change_hp(s, t, effect, false), worked = true;
      else {
        const int done = -change_hp(s, t, -defended(s, t, effect), true);
        if (k.absorb) change_hp(s, a, done, true), worked = done > 0;
        else worked = true;
        if (!s.unit[t].alive()) return;
        if (!k.absorb) shake_states(s, t, k.physical * 10);
      }
    }
    if (k.sp_effect && s.rng.percent(hit)) {
      const int moved = change_sp(s, t, harm ? -effect : effect);
      if (k.absorb) change_sp(s, a, -moved);
      worked |= moved != 0;
    }
    if (harm && !worked && (k.hp_effect || k.sp_effect)) return;
    for (int i = 0; i < 4; ++i)
      if (k.stats >> i & 1 && s.rng.percent(hit)) {
        const int base = db.unit[t].stat[i];
        s.unit[t].mod[i] = std::clamp(s.unit[t].mod[i] + (harm ? -effect : effect), -base / 2, base);
      }
    for (uint32_t m = k.states; m; m &= m - 1) {
      const int i = __builtin_ctz(m);
      if (bool(s.unit[t].state[i]) == harm || !s.rng.percent(hit)) continue;
      if (!harm) remove_state(s, t, i);
      else if (s.rng.percent(state_chance(t, i))) { add_state(s, t, i); if (i == 0) return; }
    }
  }

  void use_item(State& s, const Item& it, int t) const {
    const bool dead = s.unit[t].state[0];
    if ((it.ko_only && !dead) || (dead && !(it.cures & 1))) return;
    held(s.unit[t], [&](int i) { if (it.cures >> i & 1) remove_state(s, t, i); });
    const int hp = it.hp_pct * db.unit[t].hp / 100 + it.hp;
    if (hp) change_hp(s, t, dead ? hp - 1 : hp, false);
    change_sp(s, t, it.sp_pct * db.unit[t].sp / 100 + it.sp);
  }

  // --- the enemies' choice ---

  bool action_valid(const State& s, int u, const EnemyAction& a) const {
    if (a.skill >= 0 && !skill_usable(s, u, a.skill)) return false;
    int v = 0;
    switch (a.when) {
      case When::Always: return true;
      case When::Turn: return s.turn >= a.b && (a.a ? (s.turn - a.b) % a.a == 0 : s.turn == a.b);  // turn a * x + b
      case When::Enemies: each(s, false, [&](int) { ++v; }); break;
      case When::Hp: v = s.unit[u].hp * 100 / db.unit[u].hp; break;
      case When::Sp: v = db.unit[u].sp ? s.unit[u].sp * 100 / db.unit[u].sp : 0; break;
    }
    return v >= a.a && v <= a.b;
  }

  // RPG_RT's test, not useful(): a heal counts as effective on a unit with full HP.
  bool effective(const State& s, const Skill& k, int t) const {
    if (offensive(k)) return true;
    if (!s.unit[t].present) return false;
    if (s.unit[t].state[0]) return k.states & 1;
    if (k.hp_effect || k.sp_effect || k.stats) return true;
    for (int i = 0; i < int(db.states.size()); ++i) if (s.unit[t].state[i] && (k.states >> i & 1)) return true;
    return false;
  }

  uint32_t enemy_command(State& s, int u) const {
    const Restriction r = restriction(s.unit[u]);
    if (r == Restriction::DoNothing) return None;
    if (r != Restriction::None || s.unit[u].charged) return make(Attack, 0, random_alive(s, r != Restriction::AttackAlly));
    const auto& list = db.unit[u].actions;
    int weight[32], top = 0, sum = 0;
    const int n = std::min<int>(list.size(), 32);
    for (int i = 0; i < n; ++i) top = std::max(top, weight[i] = action_valid(s, u, list[i]) ? list[i].rating : 0);
    for (int i = 0; i < n; ++i) {  // only actions rated within 9 of the best one can be drawn
      if (weight[i] > 0) weight[i] = std::max(0, weight[i] - top + 10);
      if (weight[i] > 0 && list[i].skill >= 0) {
        const Skill& k = db.skills[list[i].skill];
        bool any = offensive(k) || (k.scope == Scope::Self && effective(s, k, u));
        if (!any && k.scope != Scope::Self) for (int t = kParty; t < kParty + db.enemies; ++t) any |= effective(s, k, t);
        if (!any) weight[i] = 0;
      }
      sum += weight[i];
    }
    if (!sum) return None;
    int roll = s.rng.range(0, sum - 1), pick = 0;
    while ((roll -= weight[pick]) >= 0) ++pick;
    const EnemyAction& a = list[pick];
    if (a.skill >= 0) {
      const Skill& k = db.skills[a.skill];
      if (k.scope != Scope::Ally) return make(UseSkill, a.skill, k.scope == Scope::Enemy ? random_alive(s, true) : u);
      int who[kEnemies], m = 0;
      for (int t = kParty; t < kParty + db.enemies; ++t) if (effective(s, k, t)) who[m++] = t;
      return make(UseSkill, a.skill, who[s.rng.range(0, m - 1)]);
    }
    switch (a.basic) {
      case Basic::Attack: return make(Attack, 0, random_alive(s, true));
      case Basic::DualAttack: return make(Dual, 0, random_alive(s, true));
      case Basic::Defend: return make(Defend);
      case Basic::Charge: return make(Charge);
      case Basic::SelfDestruct: return make(SelfDestruct);
      case Basic::Escape: return make(Escape);
      default: return make(Idle);
    }
  }

  // --- the playout policy ---

  double worth(const State& s, int me, uint32_t a) const {
    auto damage = [&](int t, double expected) {  // in units of "one enemy's HP", more for a kill
      const double hp = s.unit[t].hp;
      return std::min(expected, hp) / 100 + (expected >= hp ? 0.6 : 0);
    };
    auto heal = [&](int t, double amount) {
      const double max = db.unit[t].hp, gap = max - s.unit[t].hp;
      return std::min(amount, gap) / max * (s.unit[t].hp * 3 < max ? 4 : s.unit[t].hp * 2 < max ? 2 : 0.4);
    };
    switch (kind_of(a)) {
      case Attack: {
        const int t = target_of(a);
        return damage(t, attack_base(s, me, t) * std::clamp(attack_hit(s, me, t), 0, 100) / 100.0 * (db.unit[me].dual_attack ? 2 : 1));
      }
      case UseSkill: {
        const Skill& k = db.skills[id_of(a)];
        const bool harm = offensive(k), all = k.scope == Scope::Enemies || k.scope == Scope::Party;
        double w = -0.15 * skill_cost(me, k) / std::max<int>(1, s.unit[me].sp);
        const int from = harm ? kParty : 0, to = harm ? kParty + db.enemies : db.party;
        for (int t = from; t < to; ++t) {
          if ((!all && t != target_of(a)) || !skill_reaches(s, k, t)) continue;
          const double p = std::clamp(skill_hit(s, me, t, k), 0, 100) / 100.0;
          if (s.unit[t].state[0]) { w += 3 * p; continue; }
          if (k.hp_effect) w += harm ? damage(t, p * skill_base(s, me, t, k)) : heal(t, p * skill_base(s, me, t, k));
          for (uint32_t m = k.states & ~1u; m; m &= m - 1)
            if (const int i = __builtin_ctz(m); bool(s.unit[t].state[i]) != harm) w += harm ? 0.7 * p * state_chance(t, i) / 100 : 0.7;
          for (int i = 0; i < 4; ++i)
            if (k.stats >> i & 1) w += std::abs(s.unit[t].mod[i]) * 4 < db.unit[t].stat[i] ? 0.4 : 0;
        }
        return w;
      }
      case UseItem: {
        const Item& it = db.items[id_of(a)];
        double w = -0.1;
        for (int t = 0; t < db.party; ++t) {
          if (!it.all && t != target_of(a)) continue;
          if (s.unit[t].state[0]) { w += it.cures & 1 ? 3 : 0; continue; }
          w += heal(t, it.hp + it.hp_pct * db.unit[t].hp / 100.0);
          held(s.unit[t], [&](int i) { if (it.cures >> i & 1) w += 0.7; });
          if (db.unit[t].sp) w += 0.8 * std::min<double>(it.sp + it.sp_pct * db.unit[t].sp / 100.0, db.unit[t].sp - s.unit[t].sp) / db.unit[t].sp;
        }
        return w;
      }
      case Defend: return s.unit[me].hp * 3 < db.unit[me].hp ? 0.5 : 0.05;
      default: return -1;  // escape: left to the search
    }
  }

  static int softmax(double* w, int n, double temperature) {  // returns the best index
    const int best = int(std::max_element(w, w + n) - w);
    const double top = w[best];
    double sum = 0;
    for (int i = 0; i < n; ++i) {
      const double x = (w[i] - top) / temperature;
      sum += w[i] = x < -30 ? 0 : std::exp(x);
    }
    for (int i = 0; i < n; ++i) w[i] /= sum;
    return best;
  }

  uint32_t choose(const State& s, Rng& rng, double temperature) const {
    uint32_t a[kMaxActions];
    const int n = legal(s, a);
    double w[kMaxActions];
    for (int i = 0; i < n; ++i) w[i] = worth(s, s.cursor, a[i]);
    if (temperature <= 0) return a[std::max_element(w, w + n) - w];
    const int best = softmax(w, n, temperature);
    double roll = rng.unit();
    for (int i = 0; i < n; ++i) if ((roll -= w[i]) < 0) return a[i];
    return a[best];
  }

 public:
  void priors(const State& s, const uint32_t* a, int n, double* p) const {
    for (int i = 0; i < n; ++i) p[i] = worth(s, s.cursor, a[i]);
    softmax(p, n, 0.3);
    for (int i = 0; i < n; ++i) p[i] = 0.8 * p[i] + 0.2 / n;  // the rule can be wrong about any action
  }
};

// A sample battle: four members with different jobs against a boss that charges up, and two helpers. Made up for this directory.
inline Database sample() {
  Database d;
  enum { Sword, Fire, Ice, Holy };
  d.attributes.resize(4);
  for (int i = Fire; i <= Holy; ++i) d.attributes[i].magical = true;
  enum { Death, Poison, Sleep, Silence, Slow };
  d.states.resize(5);
  d.states[Death].name = "Knocked out", d.states[Death].priority = 100, d.states[Death].restriction = Restriction::DoNothing;
  StateDef& poison = d.states[Poison];
  poison.name = "Poison", poison.hp_lose_pct = 6, poison.hold_turns = 5, poison.auto_release = 30;
  StateDef& sleep = d.states[Sleep];
  sleep.name = "Sleep", sleep.priority = 58, sleep.restriction = Restriction::DoNothing, sleep.hold_turns = 1, sleep.auto_release = 40, sleep.release_by_damage = 50;
  StateDef& silence = d.states[Silence];
  silence.name = "Silence", silence.priority = 55, silence.seal_magical = 1, silence.hold_turns = 2, silence.auto_release = 35;
  StateDef& slow = d.states[Slow];
  slow.name = "Slow", slow.priority = 52, slow.halves = 1 << Agi, slow.hold_turns = 4, slow.auto_release = 40;

  auto skill = [&](const char* name, Scope scope, int sp, int power, int phys, int mag, uint32_t attr = 0) -> Skill& {
    Skill k;
    k.name = name, k.scope = scope, k.sp = sp, k.power = power, k.physical = phys, k.magical = mag, k.attributes = attr;
    d.skills.push_back(k);
    return d.skills.back();
  };
  skill("Power Slash", Scope::Enemy, 8, 20, 12, 0, 1 << Sword).physical_miss = true;
  skill("Flame", Scope::Enemy, 7, 30, 0, 12, 1 << Fire);
  skill("Blizzard", Scope::Enemies, 14, 20, 0, 10, 1 << Ice);
  skill("Heal", Scope::Ally, 6, 50, 0, 10);
  skill("Heal All", Scope::Party, 16, 30, 0, 9);
  Skill& revive = skill("Revive", Scope::Ally, 18, 40, 0, 0);
  revive.states = 1 << Death, revive.hp_effect = false, revive.variance = 0;
  Skill& nap = skill("Lullaby", Scope::Enemies, 10, 0, 0, 1);
  nap.states = 1 << Sleep, nap.hp_effect = false, nap.hit = 80;
  Skill& guard = skill("Protect", Scope::Party, 10, 25, 0, 0);
  guard.stats = 1 << Def, guard.hp_effect = false, guard.variance = 1;
  Skill& venom = skill("Venom Breath", Scope::Enemies, 0, 25, 4, 0);
  venom.states = 1 << Poison;
  Skill& hush = skill("Hush", Scope::Enemy, 0, 0, 0, 1);
  hush.states = 1 << Silence, hush.hp_effect = false, hush.hit = 90;
  skill("Dark Heal", Scope::Ally, 0, 70, 0, 0);

  d.items.resize(3);
  d.items[0].name = "Potion", d.items[0].hp = 120;
  d.items[1].name = "Phoenix", d.items[1].cures = 1, d.items[1].hp_pct = 30, d.items[1].ko_only = true;
  d.items[2].name = "Ether", d.items[2].sp = 30;
  d.item_count[0] = 4, d.item_count[1] = 1, d.item_count[2] = 1;

  auto unit = [&](int u, const char* name, int hp, int sp, int atk, int def, int spi, int agi, std::vector<int> skills = {}) -> UnitDef& {
    UnitDef& x = d.unit[u];
    x.name = name, x.hp = hp, x.sp = sp, x.stat[Atk] = atk, x.stat[Def] = def, x.stat[Spi] = spi, x.stat[Agi] = agi, x.skills = skills;
    return x;
  };
  d.party = 4;
  unit(0, "Hero", 330, 60, 135, 110, 70, 80, {0, 3}).weapon_attributes = 1 << Sword;
  unit(1, "Knight", 400, 30, 150, 140, 40, 55, {0, 7}).weapon_attributes = 1 << Sword;
  unit(2, "Mage", 210, 110, 60, 70, 150, 90, {1, 2, 6});
  unit(3, "Priest", 240, 120, 70, 80, 130, 70, {3, 4, 5}).half_sp = true;
  d.enemies = 3;
  UnitDef& boss = unit(4, "Warlord", 1700, 100, 255, 130, 90, 75);
  boss.attribute_rank[Holy] = 1, boss.attribute_rank[Ice] = 3, boss.state_rank[Sleep] = 4;
  boss.actions = {{Basic::Attack, -1, 50}, {Basic::Attack, 8, 48}, {Basic::Charge, -1, 49, When::Turn, 3, 2}, {Basic::DualAttack, -1, 52, When::Hp, 0, 40}};
  UnitDef& shaman = unit(5, "Shaman", 330, 100, 90, 80, 110, 85);
  shaman.attribute_rank[Fire] = 1;
  shaman.actions = {{Basic::Attack, -1, 45}, {Basic::Attack, 9, 50, When::Turn, 2, 1}, {Basic::Attack, 10, 50, When::Turn, 2, 2}};
  UnitDef& wolf = unit(6, "Wolf", 260, 0, 170, 60, 30, 120);
  wolf.attribute_rank[Fire] = 1, wolf.state_rank[Sleep] = 1;
  wolf.actions = {{Basic::Attack, -1, 50}, {Basic::Defend, -1, 44}};
  return d;
}

inline std::string describe(const Database& d, uint32_t a) {
  auto at = [&](int t) { return " -> " + d.unit[t].name; };
  switch (kind_of(a)) {
    case Attack: return "Attack" + at(target_of(a));
    case UseSkill: { const Skill& k = d.skills[id_of(a)]; return k.name + (k.scope == Scope::Enemy || k.scope == Scope::Ally ? at(target_of(a)) : ""); }
    case UseItem: return d.items[id_of(a)].name + at(target_of(a));
    case Defend: return "Defend";
    case Escape: return "Escape";
    default: return "-";
  }
}

}  // namespace battlesim::rpg2k
