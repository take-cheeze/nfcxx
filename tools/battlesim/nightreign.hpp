// Elden Ring Nightreign as two models (README.md): a fight (event driven, milliseconds) and an expedition (a route under a clock).
//
// SOURCED marks numbers published by guides and wikis (README.md lists them). Everything else is ASSUMED: a guess of the right
// order, there to make the model run. Compare choices with it; do not read its win rates as the game's.
#pragma once
#include <algorithm>
#include <cassert>
#include <string>
#include <vector>

#include "parallel.hpp"
#include "search.hpp"

namespace battlesim::nightreign {

constexpr int kMaxLevel = 15;
// SOURCED, all of this block. Runes to reach a level from the one before; HP and stamina by level.
constexpr int kRunes[kMaxLevel + 1] = {0, 0, 3698, 7922, 12347, 16978, 21818, 26869, 32137, 37624, 43335, 49271, 55439, 61840, 68479, 75358};
struct Growth { int hp[kMaxLevel + 1], stamina[kMaxLevel + 1]; };
constexpr Growth kWylderGrowth{{0, 240, 400, 460, 520, 580, 640, 700, 760, 820, 880, 940, 1000, 1040, 1080, 1120},
                               {0, 54, 60, 62, 66, 70, 74, 78, 80, 84, 88, 92, 92, 98, 100, 102}};
constexpr Growth kGuardianGrowth{{0, 280, 460, 520, 600, 660, 740, 800, 880, 940, 1020, 1080, 1160, 1200, 1240, 1280},
                                 {0, 60, 72, 76, 80, 84, 88, 92, 96, 100, 104, 108, 114, 116, 120, 124}};
constexpr Growth kIroneyeGrowth{{0, 200, 320, 360, 400, 440, 480, 540, 580, 620, 660, 700, 760, 780, 800, 820},
                                {0, 56, 62, 64, 68, 72, 76, 80, 82, 86, 90, 94, 98, 100, 102, 104}};
constexpr int kTierLevel[4] = {1, 3, 7, 10};       // level needed to wield common, uncommon, rare, legendary
constexpr int kReviveHp[4] = {0, 40, 90, 240};     // the near-death gauge with one, two and three bars
constexpr int kReviveRefill[4] = {0, 2, 9, 40};    // per second, once not hit for kReviveIdle
constexpr int kReviveIdle = 3500, kBarForgiven = 180000;  // ms; three minutes alive take a bar off
constexpr int kDownTimer = 15000;                  // by day; there is none at a night boss

// ---------------------------------------------------------------- the fight

struct Skill {  // the player at the pad, not the character
  const char* name;
  int reaction;   // ms before a wind-up is acted on
  double dodge;   // chance to time a roll against a move of difficulty 0
  double greed;   // chance to start an attack that the wind-up leaves no time for
};
constexpr Skill kNovice{"novice", 420, 0.60, 0.35}, kAverage{"average", 330, 0.78, 0.18}, kExpert{"expert", 250, 0.92, 0.06};

constexpr int kEveryone = 1 << 20;
struct Character {  // ASSUMED: damage and timing. SOURCED: growth, and what the ultimate and the passive do
  const char* name;
  const Growth* growth;
  double damage;
  int swing, recover;  // ms: start-up and recovery of a light attack
  double stance;
  int reach;           // 0 melee, 2 from afar
  double ultimate;     // in light attacks
  int rescue;          // revival HP the ultimate takes off a fallen friend; kEveryone: raises all of them at once
  bool sixth_sense;    // survives one deadly hit until the next grace
  double mark;         // damage of everybody against a boss it has marked
};
constexpr Character kWylder{"Wylder", &kWylderGrowth, 1.0, 420, 430, 1.0, 0, 9, 90, true, 1};
constexpr Character kGuardian{"Guardian", &kGuardianGrowth, 0.8, 450, 500, 1.1, 0, 6, kEveryone, false, 1};
constexpr Character kIroneye{"Ironeye", &kIroneyeGrowth, 0.62, 380, 470, 0.6, 2, 11, 90, false, 1.1};

struct Move {
  const char* name;
  int windup, recover;         // ms to the first hit, and after the last
  int hits, gap;               // ms between the hits
  double damage;
  int reach;                   // 0 melee, 1 middle, 2 anywhere
  bool area;                   // hits everyone within reach, not just the target
  double hard;                 // taken off the chance to dodge
  int weight;
};

struct Enemy {
  std::string name;
  double hp[4];                // by party size
  double stance;
  double weak_holy;            // damage factor of a holy weapon
  double phase_two;            // HP share under which it hits harder and faster; 0: never
  bool night;                  // no down timer, a wipe ends the run
  std::vector<Move> moves;
};

struct Loadout { int level = 1, tier = 0, flasks = 3; bool holy = false; };  // the party shares one

struct Party { int size = 3; Character who[3] = {kWylder, kGuardian, kIroneye}; Skill skill = kAverage; };

struct Outcome { bool won = false; int ms = 0, flasks = 0, downs = 0, deaths = 0; };  // flasks: used, by the whole party

class Fight {
 public:
  Fight(const Party& p, const Enemy& e, const Loadout& l) : p_(p), e_(e), l_(l) {
    assert(p.size >= 1 && p.size <= 3 && l.level >= 1 && l.level <= kMaxLevel && l.tier >= 0 && l.tier < 4);
    static constexpr double kTier[4] = {1.0, 1.2, 1.45, 1.75};  // ASSUMED
    damage_ = 46 * (1 + 0.09 * (l.level - 1)) * kTier[l.tier] * (l.holy ? e.weak_holy : 1);
    for (int i = 0; i < p.size; ++i) mark_ = std::max(mark_, p.who[i].mark);
    for (const Move& m : e.moves) weights_ += m.weight, quickest_ = std::min(quickest_, m.windup * 9 / 10), longest_ = std::max(longest_, m.hits);
  }

  Outcome run(uint64_t seed) const {
    S s;
    s.rng.s = seed;
    s.hp = e_.hp[p_.size], s.stance = e_.stance;
    for (int i = 0; i < p_.size; ++i) {
      Fighter& f = s.f[i];
      f.hp = max_hp(i), f.stamina = max_stamina(i), f.sense = p_.who[i].sixth_sense, f.flasks = l_.flasks;
      f.next = s.rng.range(0, 400);
    }
    s.boss_next = 1500;
    while (true) {  // the clock jumps to the next event: some hundreds in a fight, against 60 frames per second
      int who = -1, t = s.boss_next;
      for (int i = 0; i < p_.size; ++i) if (s.f[i].next < t) t = s.f[i].next, who = i;
      s.now = t;
      if (t > kTimeLimit) break;
      if (who < 0) boss(s); else fighter(s, who);
      if (s.hp <= 0) { s.out.won = true; break; }
      bool up = false;
      for (int i = 0; i < p_.size; ++i) up |= s.f[i].act != Act::Down;
      if (!up) break;
    }
    s.out.ms = std::min(s.now, kTimeLimit);
    return s.out;
  }

  int max_hp(int i) const { return p_.who[i].growth->hp[l_.level]; }
  int max_stamina(int i) const { return p_.who[i].growth->stamina[l_.level]; }
  double light_damage() const { return damage_; }

 private:
  static constexpr int kRoll = 300, kStagger = 450, kMargin = 80;  // ms: a roll must end, and leave the margin, within the gap of a combo
  static constexpr int kTimeLimit = 15 * 60 * 1000, kNever = 1 << 30;
  enum class Act : uint8_t { Ready, Swing, Heal, Rescue, Ultimate, Down };

  struct Fighter {
    double stamina = 0, gauge = 0, revive = 0;
    int hp = 0, flasks = 0, downs = 0;
    int next = 0;          // when this fighter is dealt with again
    int busy = 0;          // cannot roll before
    int seen = 0;          // stamina counted up to
    int revive_seen = 0;   // last hit on the gauge of a fallen fighter
    int risen = 0;         // when last raised
    bool sense = false;
    Act act = Act::Ready;
    int8_t friend_ = -1;
  };
  struct S {
    Rng rng;
    Fighter f[3];
    double hp = 0, stance = 0;
    int now = 0, boss_next = 0, impact = -1, wind_start = 0, last_stance = 0, broken_until = 0;
    int move = -1, hit = 0, target = 0;
    bool second_wind = false;
    Outcome out;
  };

  bool second(const S& s) const { return s.hp < e_.phase_two * e_.hp[p_.size]; }

  void recover(S& s, int i) const {  // stamina does not come back during an action
    Fighter& f = s.f[i];
    const int from = std::max(f.seen, f.busy);
    if (s.now > from) f.stamina = std::min<double>(max_stamina(i), f.stamina + 0.045 * (s.now - from));
    f.seen = s.now;
  }

  // --- the boss ---

  void boss(S& s) const {
    if (s.now < s.broken_until) { s.boss_next = s.broken_until; return; }
    if (s.move < 0) {  // choose a move and whom to go for
      int up[3], n = 0;
      for (int i = 0; i < p_.size; ++i) if (s.f[i].act != Act::Down) up[n++] = i;
      s.target = up[s.rng.range(0, n - 1)];
      const bool far = p_.who[s.target].reach > 0;
      int sum = weights_;
      if (far) { sum = 0; for (const Move& m : e_.moves) if (m.reach > 0) sum += m.weight; }
      int roll = s.rng.range(0, sum - 1);
      for (int i = 0; i < int(e_.moves.size()); ++i) {
        if (far && e_.moves[i].reach == 0) continue;
        if ((roll -= e_.moves[i].weight) < 0) { s.move = i; break; }
      }
      s.hit = 0, s.wind_start = s.now;
      s.impact = s.boss_next = s.now + int(e_.moves[s.move].windup * (second(s) ? 0.9 : 1));
      return;
    }
    const Move& m = e_.moves[s.move];
    for (int i = 0; i < p_.size; ++i)
      if (i == s.target || (m.area && p_.who[i].reach <= m.reach)) struck(s, i, m);
    if (++s.hit < m.hits) { s.impact = s.boss_next = s.now + m.gap; return; }
    s.move = -1, s.impact = -1;
    s.boss_next = s.now + int(m.recover * (second(s) ? 0.8 : 1));
  }

  void struck(S& s, int i, const Move& m) const {
    Fighter& f = s.f[i];
    if (f.act == Act::Down || f.act == Act::Ultimate) return;  // nobody is hit during an ultimate: SOURCED
    recover(s, i);
    const bool free = f.busy <= s.now - kMargin && s.now - s.wind_start >= p_.skill.reaction && f.stamina >= 8;
    if (free && s.rng.chance(p_.skill.dodge - m.hard)) {
      f.stamina -= 12;
      f.act = Act::Ready, f.busy = f.next = s.now + kRoll;
      return;
    }
    const int damage = int(m.damage * (second(s) ? 1.15 : 1) * (0.9 + 0.2 * s.rng.unit()));
    if (f.sense && damage >= f.hp) { f.sense = false, f.act = Act::Ready, f.busy = f.next = s.now + kRoll; return; }
    f.hp -= damage;
    if (f.hp > 0) { f.act = Act::Ready, f.busy = f.next = s.now + kStagger; return; }  // the hit interrupts: no damage dealt, no flask drunk
    f.hp = 0, f.act = Act::Down;
    s.out.downs += 1;
    if (p_.size == 1 && e_.night && !s.second_wind) {  // alone, one revival a night: SOURCED
      s.second_wind = true, f.hp = max_hp(i), f.act = Act::Ready, f.busy = f.next = s.now + 2500;
      return;
    }
    f.downs = std::min(3, std::max(0, f.downs - (s.now - f.risen) / kBarForgiven) + 1);
    f.revive = kReviveHp[f.downs], f.revive_seen = s.now;
    f.next = e_.night ? kNever : s.now + kDownTimer;
  }

  // --- the players ---

  void hurt_boss(S& s, double damage, double stance) const {
    if (s.now < s.broken_until) damage *= 1.3;
    s.hp -= damage * mark_;
    if (s.now < s.broken_until) return;
    if (s.now - s.last_stance > 8000) s.stance = e_.stance;
    s.last_stance = s.now;
    if ((s.stance -= stance) > 0) return;
    s.stance = e_.stance;
    s.broken_until = s.now + 4500;
    s.move = -1, s.impact = -1, s.boss_next = s.broken_until;
    s.hp -= 5 * damage_;  // the critical hit
  }

  bool mend(S& s, int k, int by) const {  // true: still down
    Fighter& g = s.f[k];
    if (g.act != Act::Down) return false;
    const int idle = s.now - g.revive_seen - kReviveIdle;
    if (idle > 0) g.revive = std::min<double>(kReviveHp[g.downs], g.revive + kReviveRefill[g.downs] * idle / 1000.0);
    g.revive_seen = s.now;
    if ((g.revive -= by) > 0) return true;
    g.act = Act::Ready, g.hp = max_hp(k) / 2, g.risen = s.now, g.next = g.busy = s.now + 900;  // half health: SOURCED
    return false;
  }

  void fighter(S& s, int i) const {
    Fighter& f = s.f[i];
    const Character& c = p_.who[i];
    recover(s, i);
    switch (f.act) {
      case Act::Down:  // the timer ran out: back at a grace, a level and the runes are gone (counted by the expedition)
        s.out.deaths += 1;
        f.act = Act::Ready, f.hp = max_hp(i), f.downs = 0, f.busy = f.next = s.now + 20000;
        return;
      case Act::Swing:
        hurt_boss(s, damage_ * c.damage, 10 * c.stance);
        f.gauge += 0.022;
        f.act = Act::Ready, f.next = f.busy = s.now + c.recover;
        return;
      case Act::Ultimate:
        hurt_boss(s, damage_ * c.damage * c.ultimate, 40 * c.stance);
        for (int k = 0; k < p_.size; ++k) if (k == f.friend_ || c.rescue == kEveryone) mend(s, k, c.rescue);
        f.friend_ = -1;
        f.act = Act::Ready, f.next = f.busy = s.now + 700;
        return;
      case Act::Heal:
        f.hp = std::min(max_hp(i), f.hp + max_hp(i) * 6 / 10);
        f.act = Act::Ready, f.next = f.busy = s.now + 500;
        return;
      case Act::Rescue: {
        if (mend(s, f.friend_, c.reach ? 9 : 13) && !e_.night) s.f[f.friend_].next += c.swing + c.recover;  // progress stops the timer
        f.friend_ = -1;
        f.act = Act::Ready, f.next = f.busy = s.now + c.recover;
        return;
      }
      case Act::Ready: break;
    }
    // A decision. A player who knows the boss acts only when done in time to roll away from the next hit: the one on its way, once
    // seen, or else the earliest that could still come. Greed ignores that. Someone else's trouble is an opening.
    const bool open = s.now < s.broken_until - 1500;  // spend freely, but not up to the moment it wakes
    const bool seen = s.impact >= 0 && s.now - s.wind_start >= p_.skill.reaction;
    const bool mine = !seen || s.target == i || (e_.moves[s.move].area && c.reach <= e_.moves[s.move].reach);
    const int hit = seen ? s.impact : (s.move < 0 ? s.boss_next : s.wind_start) + quickest_;
    auto fits = [&](int ms, int after) { return !mine || s.now + ms + after + kMargin < hit || s.rng.chance(p_.skill.greed); };
    auto start = [&](Act a, int ms, int stamina) { f.act = a, f.next = s.now + ms, f.busy = f.next + c.recover, f.stamina -= stamina; };
    const int max = max_hp(i);
    if (f.hp * 100 < max * 45 && f.flasks > 0 && fits(900, 500)) { f.flasks -= 1, s.out.flasks += 1; start(Act::Heal, 900, 0); return; }
    for (int k = 0; k < p_.size; ++k) {
      const Fighter& g = s.f[k];
      if (g.act == Act::Down && f.gauge >= 1) { f.gauge = 0, f.friend_ = int8_t(k); start(Act::Ultimate, 900, 0); return; }
      if (g.act != Act::Down || (g.downs == 3 && f.hp * 2 < max)) continue;
      if (f.stamina >= 10 && fits(c.swing, c.recover)) { f.friend_ = int8_t(k); start(Act::Rescue, c.swing + (g.revive == kReviveHp[g.downs] ? 700 : 0), 10); return; }
    }
    if (f.gauge >= 1 && fits(900, 700)) { f.gauge = 0; start(Act::Ultimate, 900, 0); return; }
    if (f.stamina >= (open ? 10 : 10 + 12 * longest_) && fits(c.swing, c.recover)) { start(Act::Swing, c.swing, 10); return; }  // keeps the rolls for the longest combo
    f.next = seen && mine ? std::max(s.now + 60, s.impact + 10) : s.now + 150, f.busy = s.now;
  }

  const Party& p_;
  const Enemy& e_;
  Loadout l_;
  double damage_ = 0, mark_ = 1;
  int weights_ = 0, quickest_ = 1 << 20, longest_ = 1;
};

// Gladius, Beast of Night. SOURCED: HP alone (11,328) and for three (33,984), holy damage negation of -35 %. The rest, the moves too, is ASSUMED;
// the damage is set so that three average players at level 12 win now and then, which is where comparisons say most.
inline Enemy gladius() {
  return {"Gladius", {0, 11328, 22656, 33984}, 260, 1.35, 0.5, true, {
      {"bite", 620, 900, 1, 0, 160, 0, false, 0.02, 30},
      {"chain sweep", 850, 1300, 2, 480, 180, 1, true, 0.08, 25},
      {"charge", 1100, 1500, 1, 0, 230, 2, false, 0.05, 25},
      {"triple split", 900, 1700, 3, 420, 145, 2, false, 0.10, 15},
      {"fire breath", 1300, 2000, 1, 0, 265, 2, true, 0.00, 10}}};
}

inline Enemy scaled(std::string name, double trio, double damage, double stance, bool night, double holy = 1) {  // ASSUMED
  return {name, {0, trio / 3, trio * 2 / 3, trio}, stance, holy, 0, night, {
      {"slash", 650, 1000, 1, 0, damage, 0, false, 0.00, 40},
      {"combo", 700, 1300, 2, 450, damage * 0.8, 1, false, 0.05, 30},
      {"leap", 1000, 1400, 1, 0, damage * 1.4, 2, true, 0.03, 30}}};
}

// ---------------------------------------------------------------- the expedition

enum Foe { Camp, Fort, FieldBoss, NightOne, NightTwo, Nightlord, kFoes };

inline std::vector<Enemy> foes() {
  return {scaled("camp", 2600, 75, 80, false), scaled("fort", 5200, 105, 120, false, 1.1), scaled("field boss", 11500, 150, 170, false),
          scaled("night 1 boss", 15000, 150, 200, true), scaled("night 2 boss", 25000, 210, 240, true), gladius()};
}

// What fights cost and give, by loadout: samples of whole outcomes, so that a long fight stays paired with many flasks used.
class FightTable {
 public:
  static constexpr int kSamples = 48, kFlaskSteps = 3;  // 2, 5 and 8 flasks each

  FightTable(const Party& party, uint64_t seed, int samples = kSamples) : n_(samples), size_(party.size), foes_(foes()) {
    const int cells = kFoes * kMaxLevel * 4 * 2 * kFlaskSteps;
    all_.resize(size_t(cells) * n_), win_.resize(cells);
    parallel(cells, [&](int c) {
      Loadout l;
      int x = c;
      l.flasks = 2 + 3 * (x % kFlaskSteps), x /= kFlaskSteps;
      l.holy = x % 2, x /= 2;
      l.tier = x % 4, x /= 4;
      l.level = 1 + x % kMaxLevel, x /= kMaxLevel;
      const Fight f(party, foes_[x], l);
      int won = 0;
      for (int i = 0; i < n_; ++i) won += (all_[size_t(c) * n_ + i] = f.run(mix(seed, i))).won;  // the same dice for every cell
      win_[c] = (won + 0.5f) / (n_ + 1);
    });
  }
  const Outcome& draw(Foe foe, const Loadout& l, Rng& rng) const { return all_[size_t(cell(foe, l)) * n_ + rng.range(0, n_ - 1)]; }
  double win(Foe foe, const Loadout& l) const { return win_[cell(foe, l)]; }
  int party_size() const { return size_; }

 private:
  static int cell(Foe foe, const Loadout& l) {
    const int step = std::clamp((l.flasks - 1) / 3, 0, kFlaskSteps - 1);
    return (((foe * kMaxLevel + l.level - 1) * 4 + l.tier) * 2 + l.holy) * kFlaskSteps + step;
  }
  int n_, size_;
  std::vector<Enemy> foes_;
  std::vector<Outcome> all_;
  std::vector<float> win_;
};

enum class Site : uint8_t { Grace, Church, Camp, Fort, FieldBoss };
struct Place { Site site; float x, y; };

constexpr int kPlaces = 30;
struct Map { Place place[kPlaces]; float circle[2][2][2]; };  // circle[day][first or second] = its centre

inline Map random_map(uint64_t seed) {
  Rng r{seed};
  Map m;
  for (int i = 0; i < kPlaces; ++i) {
    m.place[i].site = i < 6 ? Site::Grace : i < 11 ? Site::Church : i < 19 ? Site::Camp : i < 25 ? Site::Fort : Site::FieldBoss;
    m.place[i].x = float(r.unit() * 1000), m.place[i].y = float(r.unit() * 1000);
  }
  for (auto& day : m.circle) {
    const double x = 300 + 400 * r.unit(), y = 300 + 400 * r.unit();
    day[0][0] = float(x), day[0][1] = float(y);
    day[1][0] = float(x + 200 * (r.unit() - 0.5)), day[1][1] = float(y + 200 * (r.unit() - 0.5));
  }
  return m;
}

// Seconds of a day. SOURCED (one guide's timing): the first circle closes from 4:30 to 7:30, the second from 11:00 to 14:00.
constexpr double kClose[2][2] = {{270, 450}, {660, 840}};
constexpr double kDay = 840;

struct Run {
  Rng rng;
  Loadout l;
  uint32_t left = (1u << kPlaces) - 1;  // places not used up
  int pile = 0;                         // runes dropped at place pile_at, with those of the lost level
  int8_t pile_at = -1;
  bool fallen = false;                  // a level lost and not bought back: no second one is taken
  float x = 500, y = 500, clock = 0;
  int runes = 0, flasks = 3;            // flasks: left of l.flasks, per head
  int8_t day = 0;
  bool over = false;
  float result = 0;                     // the chance to beat the Nightlord, once over
};

class Expedition {
 public:
  using State = Run;
  static constexpr uint32_t kNightfall = kPlaces;  // go to the circle and wait for the night boss

  Expedition(const Map& m, const FightTable& t, double playout_noise = 0.05) : map(m), fights(t), noise(playout_noise) {}
  const Map& map;
  const FightTable& fights;
  double noise;

  Run start(uint64_t seed) const { Run r; r.rng.s = seed; return r; }
  bool terminal(const Run& r) const { return r.over; }
  double value(const Run& r) const { return r.result; }

  int legal(const Run& r, uint32_t* out) const {
    int n = 0;
    for (int i = 0; i < kPlaces; ++i) if ((r.left >> i & 1) && inside(r, i)) out[n++] = i;
    out[n++] = kNightfall;
    return n;
  }

  void apply(Run& r, uint32_t a) const {
    if (a == kNightfall) { night(r); return; }
    const Place& p = map.place[a];
    r.clock += float(travel(r, p)), r.x = p.x, r.y = p.y;
    if (r.pile_at == int(a)) r.runes += r.pile, r.pile = 0, r.pile_at = -1;
    switch (p.site) {
      case Site::Grace: rest(r); r.clock += 8; break;  // stays open, but a second visit only makes sense with new runes
      case Site::Church: r.left &= ~(1u << a), r.l.flasks = std::min(8, r.l.flasks + 1), r.flasks = std::min(8, r.flasks + 1), r.clock += 6; break;
      case Site::Camp: fight(r, a, nightreign::Camp, 7000, 0.35, 0.05); break;
      case Site::Fort: fight(r, a, nightreign::Fort, 13000, 0.55, 0.35); break;
      case Site::FieldBoss: fight(r, a, nightreign::FieldBoss, 30000, 0.80, 0.10); break;
    }
    if (r.clock >= kDay) night(r);
  }

  // The rule of thumb: runes and gear per second, churches when near, a grace when a level can be bought, no fight likely lost.
  double worth(const Run& r, uint32_t a) const {
    if (a == kNightfall) return 0.02;
    const Place& p = map.place[a];
    const double t = travel(r, p);
    int up = 0;
    for (int have = r.runes; r.l.level + up < kMaxLevel && have >= kRunes[r.l.level + up + 1]; ++up) have -= kRunes[r.l.level + up];
    switch (p.site) {
      case Site::Grace: return (0.6 * up + 0.25 * (r.l.flasks - r.flasks)) * 60 / (t + 20);
      case Site::Church: return r.l.flasks < 8 ? 0.7 * 60 / (t + 20) : 0;
      default: break;
    }
    const Foe f = foe_of(p.site);
    const double win = fights.win(f, now(r)), gain = p.site == Site::Camp ? 0.45 : p.site == Site::Fort ? 0.8 : 1.5;
    return (win * win * (gain + (r.pile_at == int(a) ? r.pile / 20000.0 : 0)) - (1 - win)) * 60 / (t + 40);
  }

  uint32_t rollout(const Run& r, Rng& rng) const {
    uint32_t a[kMaxActions];
    double w[kMaxActions];
    const int n = legal(r, a);
    priors_at(r, a, n, w, noise);
    double roll = rng.unit();
    for (int i = 0; i < n; ++i) if ((roll -= w[i]) < 0) return a[i];
    return a[std::max_element(w, w + n) - w];
  }
  uint32_t greedy(const Run& r) const {
    uint32_t a[kMaxActions];
    const int n = legal(r, a);
    return *std::max_element(a, a + n, [&](uint32_t x, uint32_t y) { return worth(r, x) < worth(r, y); });
  }
  void priors(const Run& r, const uint32_t* a, int n, double* p) const {
    priors_at(r, a, n, p, 0.3);
    for (int i = 0; i < n; ++i) p[i] = 0.8 * p[i] + 0.2 / n;
  }

  std::string describe(uint32_t a) const {
    static const char* names[] = {"grace", "church", "camp", "fort", "field boss"};
    return a == kNightfall ? "nightfall" : names[int(map.place[a].site)];
  }

 private:
  static constexpr double kSpeed = 9;  // map units per second; ASSUMED: two minutes across

  static Foe foe_of(Site s) { return s == Site::Camp ? nightreign::Camp : s == Site::Fort ? nightreign::Fort : nightreign::FieldBoss; }
  static Loadout now(const Run& r) {
    Loadout l = r.l;
    l.flasks = r.flasks;
    while (l.level < kTierLevel[l.tier]) --l.tier;
    return l;
  }
  double travel(const Run& r, const Place& p) const { return std::hypot(p.x - r.x, p.y - r.y) / kSpeed; }

  bool inside(const Run& r, int i) const {  // still dry on arrival
    static constexpr double kRadius[3] = {1500, 420, 90};
    const Place& p = map.place[i];
    const double at = r.clock + travel(r, p);
    for (int c = 0; c < 2; ++c) {
      if (at <= kClose[c][0]) return true;
      const double done = std::min(1.0, (at - kClose[c][0]) / (kClose[c][1] - kClose[c][0]));
      const double radius = kRadius[c] + (kRadius[c + 1] - kRadius[c]) * done;
      if (std::hypot(p.x - map.circle[r.day][c][0], p.y - map.circle[r.day][c][1]) > radius) return false;
    }
    return at < kDay;
  }

  static void rest(Run& r) {
    r.flasks = r.l.flasks;
    while (r.l.level < kMaxLevel && r.runes >= kRunes[r.l.level + 1]) r.runes -= kRunes[++r.l.level], r.fallen = false;
  }

  void fight(Run& r, int place, Foe f, int runes, double gear, double holy) const {
    const Outcome& o = fights.draw(f, now(r), r.rng);
    const int n = fights.party_size();
    r.clock += float(o.ms) / 1000 + 10;
    r.flasks = std::max(0, r.flasks - (o.flasks + n - 1) / n);
    if (!o.won) {  // everyone died. SOURCED: at most one level is lost, and the runes stay there until the next death
      r.pile = r.runes, r.pile_at = int8_t(place), r.runes = 0;
      if (!r.fallen && r.l.level > 1) r.pile += kRunes[r.l.level--], r.fallen = true;
      r.flasks = r.l.flasks, r.clock += 30;
      return;
    }
    r.left &= ~(1u << place);
    r.runes += runes;
    if (r.rng.chance(gear)) r.l.tier = std::min(3, r.l.tier + 1);
    if (r.rng.chance(holy)) r.l.holy = true;
  }

  void night(Run& r) const {
    rest(r);  // at the tree, before the boss
    if (!fights.draw(r.day ? NightTwo : NightOne, now(r), r.rng).won) { r.over = true; return; }
    r.runes += r.day ? 80000 : 45000;
    rest(r);
    if (r.day == 1) { r.over = true, r.result = float(fights.win(Nightlord, now(r))); return; }  // the chance itself, not a dice roll: less noise
    r.day = 1, r.clock = 0;
  }

  void priors_at(const Run& r, const uint32_t* a, int n, double* w, double temperature) const {
    double top = -1e9, sum = 0;
    for (int i = 0; i < n; ++i) top = std::max(top, w[i] = worth(r, a[i]));
    for (int i = 0; i < n; ++i) { const double x = (w[i] - top) / temperature; sum += w[i] = x < -30 ? 0 : std::exp(x); }
    for (int i = 0; i < n; ++i) w[i] /= sum;
  }
};

}  // namespace battlesim::nightreign
