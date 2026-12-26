// Reads RPG Maker 2000's RPG_RT.ldb and makes battles of it for rpg2k.hpp. What the model cannot do is dropped and listed in
// Project::Battle::notes, never silently assumed away.
#pragma once
#include <iconv.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

#include "rpg2k.hpp"

namespace battlesim::rpg2k {

namespace lcf {
struct Reader {  // integers are big endian groups of 7 bits
  const uint8_t *p, *end;
  explicit Reader(const std::string& s) : p(reinterpret_cast<const uint8_t*>(s.data())), end(p + s.size()) {}
  bool more() const { return p < end; }
  int number() {
    uint32_t v = 0;
    for (int i = 0; i < 5; ++i) {
      if (p >= end) throw std::runtime_error("RPG_RT.ldb: unexpected end");
      v = v << 7 | (*p & 127);
      if (*p++ < 128) return int(v);
    }
    throw std::runtime_error("RPG_RT.ldb: bad number");
  }
  std::string bytes() {
    const int n = number();
    if (n < 0 || n > end - p) throw std::runtime_error("RPG_RT.ldb: chunk past the end");
    p += n;
    return std::string(reinterpret_cast<const char*>(p - n), n);
  }
};

struct Row {
  std::map<int, std::string> field;
  bool has(int k) const { return field.count(k); }
  int number(int k, int otherwise) const { const auto it = field.find(k); return it == field.end() ? otherwise : Reader(it->second).number(); }
  std::string raw(int k) const { const auto it = field.find(k); return it == field.end() ? std::string() : it->second; }
  int byte(int k, int i, int otherwise) const { const auto it = field.find(k); return it == field.end() || i >= int(it->second.size()) ? otherwise : uint8_t(it->second[i]); }
  int word(int k, int i) const { return int16_t(byte(k, 2 * i, 0) | byte(k, 2 * i + 1, 0) << 8); }
  uint64_t flags(int k, int most) const {
    uint64_t v = 0;
    for (int i = 0; i < most; ++i) if (byte(k, i, 0)) v |= uint64_t(1) << i;
    return v;
  }
  std::string text(int k) const {  // Japanese projects: code page 932
    std::string in = raw(k), out(in.size() * 3 + 1, '\0');
    const iconv_t c = iconv_open("UTF-8", "CP932");
    if (c == iconv_t(-1)) return in;
    char *from = in.data(), *to = out.data();
    size_t a = in.size(), b = out.size();
    const size_t r = iconv(c, &from, &a, &to, &b);
    iconv_close(c);
    return r == size_t(-1) ? in : out.substr(0, out.size() - b);
  }
};
using Table = std::map<int, Row>;

inline Row row(Reader& r) {
  Row x;
  while (r.more()) {
    const int id = r.number();
    if (!id) break;
    x.field[id] = r.bytes();
  }
  return x;
}
inline Table table(const std::string& s) {
  Table t;
  if (s.empty()) return t;
  Reader r(s);
  for (int n = r.number(); n-- > 0;) { const int id = r.number(); t[id] = row(r); }
  return t;
}
}  // namespace lcf

class Project {
 public:
  struct Battle { Database db; std::vector<std::string> equipment, notes; };
  struct Options {
    std::vector<int> actors = {1, 2, 3, 4};
    int level = 0;      // 0: each actor's own first level
    int gear = 0;       // the best equipment and medicine that a shop sells up to this price; 0: what the actor starts with, no medicine
  };

  // What event commands (code 10720, "shop") sell: codes, indents, a text and numbers follow each other; a shop's goods are
  // its numbers from the fifth on.
  static void goods(const std::string& commands, std::set<int>& out) {
    lcf::Reader r(commands);
    while (r.more()) {
      const int code = r.number();
      r.number(), r.bytes();
      for (int i = 0, n = r.number(); i < n; ++i) { const int v = r.number(); if (code == 10720 && i >= 4) out.insert(v); }
    }
  }

  explicit Project(const std::string& dir) {
    std::ifstream f(dir + "/RPG_RT.ldb", std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + dir + "/RPG_RT.ldb");
    const std::string all((std::istreambuf_iterator<char>(f)), {});
    lcf::Reader r(all);
    if (r.bytes() != "LcfDataBase") throw std::runtime_error("not an RPG Maker database");
    std::map<int, std::string> part;
    while (r.more()) { const int id = r.number(); if (!id) break; part[id] = r.bytes(); }
    for (const auto& [id, e] : lcf::table(part[25])) goods(e.raw(22), sold_);
    for (const auto& file : std::filesystem::directory_iterator(dir)) {
      std::string ext = file.path().extension().string();
      for (char& c : ext) c = char(std::tolower(uint8_t(c)));
      if (ext != ".lmu") continue;
      std::ifstream m(file.path(), std::ios::binary);
      const std::string map((std::istreambuf_iterator<char>(m)), {});
      lcf::Reader x(map);
      if (x.bytes() != "LcfMapUnit") continue;
      for (const auto& [n, event] : lcf::table(lcf::row(x).raw(81)))
        for (const auto& [k, page] : lcf::table(event.raw(5))) goods(page.raw(52), sold_);
    }
    if (part.count(29) || part.count(30)) throw std::runtime_error("an RPG Maker 2003 database: its battle system is another one");
    actors_ = lcf::table(part[11]), skills_ = lcf::table(part[12]), items_ = lcf::table(part[13]), enemies_ = lcf::table(part[14]);
    troops_ = lcf::table(part[15]), attributes_ = lcf::table(part[17]), states_ = lcf::table(part[18]);
  }

  int goods() const { return int(sold_.size()); }
  std::vector<int> troops() const {  // those with an enemy
    std::vector<int> v;
    for (const auto& [id, t] : troops_) if (!lcf::table(t.raw(2)).empty()) v.push_back(id);
    return v;
  }
  std::string troop_name(int id) const { return troops_.at(id).text(1); }

  Battle battle(int troop, const Options& o) const {
    Battle b;
    Database& d = b.db;
    std::set<std::string> notes;
    if (!troops_.count(troop)) throw std::runtime_error("no such troop");
    const auto last = [](const lcf::Table& t) { return t.empty() ? 0 : t.rbegin()->first; };
    if (last(states_) > kStates || last(attributes_) > kAttributes) notes.insert("states or attributes past the model's limit are left out");
    d.attributes.resize(std::min(last(attributes_), kAttributes));
    for (const auto& [id, a] : attributes_) {
      if (id > kAttributes) continue;
      Attribute& x = d.attributes[id - 1];
      x.magical = a.number(2, 0);
      static const int kRate[5] = {300, 200, 100, 50, 0};
      for (int i = 0; i < 5; ++i) x.rate[i] = a.number(11 + i, kRate[i]);
    }
    d.states.resize(std::min(last(states_), kStates));
    for (const auto& [id, s] : states_) {
      if (id > kStates) continue;
      StateDef& x = d.states[id - 1];
      x.name = s.text(1), x.priority = s.number(4, 50), x.restriction = Restriction(std::clamp(s.number(5, 0), 0, 3));
      static const int kRate[5] = {100, 80, 60, 30, 0};
      for (int i = 0; i < 5; ++i) x.rate[i] = s.number(11 + i, kRate[i]);
      x.hold_turns = s.number(21, 0), x.auto_release = s.number(22, 0), x.release_by_damage = s.number(23, 0);
      const int how = s.number(30, 2);
      int stats = 0;
      for (int i = 0; i < 4; ++i) stats |= (s.number(31 + i, 0) != 0) << i;
      x.halves = how == 0 ? stats : 0, x.doubles = how == 1 ? stats : 0;
      x.hit_ratio = s.number(35, 100);
      if (s.number(41, 0)) x.seal_physical = s.number(42, 0);
      if (s.number(43, 0)) x.seal_magical = s.number(44, 0);
      x.hp_lose_pct = s.number(61, 0), x.hp_lose = s.number(62, 0), x.sp_lose_pct = s.number(65, 0), x.sp_lose = s.number(66, 0);
    }
    if (d.states.empty()) d.states.resize(1);
    d.states[0].restriction = Restriction::DoNothing;

    std::map<int, int> known;  // the skills in use, numbered from 0
    const auto skill = [&](int id) {
      if (const auto it = known.find(id); it != known.end()) return it->second;
      const auto it = skills_.find(id);
      if (it == skills_.end() || known.size() > 255) return known[id] = -1;
      const lcf::Row& s = it->second;
      if (s.number(8, 0)) { notes.insert("skill " + s.text(1) + ": a switch or travel skill, left out"); return known[id] = -1; }
      Skill k;
      k.name = s.text(1), k.scope = Scope(std::clamp(s.number(12, 0), 0, 4)), k.sp = s.number(11, 0);
      k.physical = s.number(21, 0), k.magical = s.number(22, 3), k.variance = s.number(23, 4), k.power = s.number(24, 0), k.hit = s.number(25, 100);
      k.physical_miss = s.number(7, 0) == 3, k.hp_effect = s.number(31, 0), k.sp_effect = s.number(32, 0);
      for (int i = 0; i < 4; ++i) k.stats |= (s.number(33 + i, 0) != 0) << i;
      k.absorb = s.number(37, 0), k.ignore_defense = s.number(38, 0);
      k.states = uint32_t(s.flags(42, int(d.states.size()))), k.attributes = s.flags(44, int(d.attributes.size()));
      if (s.number(45, 0)) notes.insert("skill " + k.name + ": its change of attribute ranks is not modelled");
      d.skills.push_back(k);
      return known[id] = int(d.skills.size()) - 1;
    };

    for (int id : o.actors) {
      const auto it = actors_.find(id);
      if (it == actors_.end()) throw std::runtime_error("no such actor");
      if (d.party == kParty) throw std::runtime_error("at most four actors");
      actor(d.unit[d.party++], id, it->second, o, d, skill, b.equipment);
    }
    if (o.gear > 0) medicine(d, o.gear);

    long level = 0;
    for (int id : o.actors) level += o.level ? o.level : actors_.at(id).number(7, 1);
    level /= long(o.actors.size());
    const lcf::Row& t = troops_.at(troop);
    for (const auto& [slot, m] : lcf::table(t.raw(2))) {
      const auto it = enemies_.find(m.number(1, 1));
      if (it == enemies_.end()) continue;
      if (m.number(4, 0)) { notes.insert("hidden enemy " + it->second.text(1) + ": left out"); continue; }
      if (d.enemies == kEnemies) { notes.insert("more than eight enemies"); break; }
      enemy(d.unit[kParty + d.enemies++], it->second, int(level), skill, notes, d);
    }
    if (!d.enemies) throw std::runtime_error("the troop has no visible enemy");
    for (const auto& [n, page] : lcf::table(t.raw(11)))
      if (page.raw(12).size() > 4) { notes.insert("the troop has battle events: not run"); break; }
    b.notes.assign(notes.begin(), notes.end());
    return b;
  }

 private:
  static bool usable(const lcf::Row& item, int actor) { return item.byte(62, actor - 1, 1); }

  template <class F>
  void actor(UnitDef& u, int id, const lcf::Row& a, const Options& o, Database& d, F skill, std::vector<std::string>& worn) const {
    const int level = o.level ? o.level : a.number(7, 1), levels = int(a.raw(31).size()) / 12, at = std::clamp(level, 1, std::max(1, levels)) - 1;
    const auto curve = [&](int stat) { return a.word(31, stat * levels + at); };  // stat after stat, each by level
    u.name = a.text(1), u.hp = std::max(1, curve(0)), u.sp = std::max(0, curve(1));
    for (int i = 0; i < 4; ++i) u.stat[i] = curve(2 + i);
    u.strong_defense = a.number(24, 0);
    for (int i = 0; i < int(d.states.size()); ++i) u.state_rank[i] = uint8_t(std::min(4, a.byte(72, i, 2)));
    for (int i = 0; i < int(d.attributes.size()); ++i) u.attribute_rank[i] = uint8_t(std::min(4, a.byte(74, i, 2)));
    for (const auto& [n, l] : lcf::table(a.raw(63)))
      if (l.number(1, 1) <= level) if (const int k = skill(l.number(2, 1)); k >= 0 && std::count(u.skills.begin(), u.skills.end(), k) == 0) u.skills.push_back(k);

    int gear[5];
    for (int i = 0; i < 5; ++i) gear[i] = a.word(51, i);
    const bool two = a.number(21, 0);  // a weapon in each hand
    if (o.gear > 0 && !a.number(22, 0)) {
      for (int slot = 0; slot < 5; ++slot) {
        const int type = slot == 1 && two ? 1 : slot + 1;
        const auto worth = [&](const lcf::Row& i) { return type == 1 ? i.number(11, 0) * 2 + i.number(13, 0) : i.number(12, 0) * 2 + i.number(13, 0) + i.number(14, 0); };
        int best = items_.count(gear[slot]) && items_.at(gear[slot]).number(3, 0) == type ? worth(items_.at(gear[slot])) : 0;
        for (const auto& [n, i] : items_)
          if (sold_.count(n) && i.number(3, 0) == type && i.number(5, 0) <= o.gear && !i.number(29, 0) && usable(i, id) && worth(i) > best) best = worth(i), gear[slot] = n;
      }
      if (items_.count(gear[0]) && items_.at(gear[0]).number(15, 0)) gear[1] = 0;
      if (two && items_.count(gear[1]) && items_.at(gear[1]).number(15, 0)) gear[1] = 0;
    }
    int hit = -1, critical = 0;
    uint64_t guarded = 0;
    std::string list;
    for (int g : gear) {
      const auto it = items_.find(g);
      if (it == items_.end()) continue;
      const lcf::Row& i = it->second;
      for (int k = 0; k < 4; ++k) u.stat[k] += i.number(11 + k, 0);
      list += (list.empty() ? "" : ", ") + i.text(1);
      if (i.number(3, 0) == 1) {
        hit = std::max(hit, i.number(17, 90)), critical = std::max(critical, i.number(18, 0));
        u.weapon_attributes |= i.flags(66, int(d.attributes.size())), u.weapon_states |= uint32_t(i.flags(64, int(d.states.size())));
        u.weapon_state_chance = std::max(u.weapon_state_chance, i.number(67, 0));
        u.preemptive |= i.number(21, 0) != 0, u.dual_attack |= i.number(22, 0) != 0, u.attack_all |= i.number(23, 0) != 0, u.ignores_evasion |= i.number(24, 0) != 0;
      } else {
        guarded |= i.flags(66, int(d.attributes.size()));
        for (int k = 0; k < int(d.states.size()); ++k) if (i.byte(64, k, 0)) u.state_guard[k] = uint8_t(std::max<int>(u.state_guard[k], std::min(100, i.number(67, 0))));
        u.prevents_critical |= i.number(25, 0) != 0, u.evasion_up |= i.number(26, 0) != 0, u.half_sp |= i.number(27, 0) != 0;
      }
    }
    for (int i = 0; i < int(d.attributes.size()); ++i) if (guarded >> i & 1 && u.attribute_rank[i] < 4) u.attribute_rank[i] += 1;
    for (int& x : u.stat) x = std::clamp(x, 1, 999);
    u.hit = hit < 0 ? 90 : hit;
    u.crit_permille = (a.number(9, 1) ? 1000 / std::max(1, a.number(10, 30)) : 0) + critical * 10;
    worn.push_back(list);
  }

  void medicine(Database& d, int price) const {  // three each of the best for HP, for SP, and against death
    int best[3] = {0, 0, 0}, worth[3] = {0, 0, 0};
    for (const auto& [n, i] : items_) {
      if (!sold_.count(n) || i.number(3, 0) != 6 || i.number(5, 0) > price) continue;
      const int hp = i.number(33, 0) + 5 * i.number(32, 0), sp = i.number(35, 0) + 2 * i.number(34, 0);
      const int value[3] = {i.number(38, 0) ? 0 : hp, i.number(38, 0) ? 0 : sp, i.byte(64, 0, 0) ? 1 + hp : 0};
      for (int k = 0; k < 3; ++k) if (value[k] > worth[k]) worth[k] = value[k], best[k] = n;
    }
    std::set<int> bag(best, best + 3);
    bag.erase(0);
    for (int n : bag) {
      const lcf::Row& i = items_.at(n);
      Item x;
      x.name = i.text(1), x.all = i.number(31, 0), x.hp_pct = i.number(32, 0), x.hp = i.number(33, 0), x.sp_pct = i.number(34, 0), x.sp = i.number(35, 0);
      x.ko_only = i.number(38, 0), x.cures = uint32_t(i.flags(64, int(d.states.size())));
      d.item_count[d.items.size()] = 3;
      d.items.push_back(x);
    }
  }

  template <class F>
  static void enemy(UnitDef& u, const lcf::Row& e, int level, F skill, std::set<std::string>& notes, const Database& d) {
    u.name = e.text(1), u.hp = std::max(1, e.number(4, 10)), u.sp = e.number(5, 10);
    for (int i = 0; i < 4; ++i) u.stat[i] = std::max(1, e.number(6 + i, 10));
    u.hit = e.number(26, 0) ? 70 : 90;
    u.crit_permille = e.number(21, 0) ? 1000 / std::max(1, e.number(22, 30)) : 0;
    for (int i = 0; i < int(d.states.size()); ++i) u.state_rank[i] = uint8_t(std::min(4, e.byte(32, i, 1)));  // B for enemies
    for (int i = 0; i < int(d.attributes.size()); ++i) u.attribute_rank[i] = uint8_t(std::min(4, e.byte(34, i, 2)));
    for (const auto& [n, a] : lcf::table(e.raw(42))) {
      EnemyAction x;
      const int kind = a.number(1, 0), when = a.number(5, 0), p1 = a.number(6, 0), p2 = a.number(7, 0);
      x.rating = a.number(13, 50), x.a = p1, x.b = p2;
      if (kind == 2) { notes.insert(u.name + ": a transformation is left out"); continue; }
      if (kind == 1 && (x.skill = skill(a.number(3, 1))) < 0) continue;
      x.basic = Basic(std::clamp(a.number(2, 0), 0, 7));
      switch (when) {
        case 0: break;
        case 1: notes.insert(u.name + ": an action that waits for a switch is left out"); continue;
        case 2: x.when = When::Turn; break;
        case 3: x.when = When::Enemies; break;
        case 4: x.when = When::Hp; break;
        case 5: x.when = When::Sp; break;
        case 6: if (level < p1 || level > p2) continue; break;
        default: notes.insert(u.name + ": an action by the party's exhaustion is left out"); continue;
      }
      u.actions.push_back(x);
    }
  }

  lcf::Table actors_, skills_, items_, enemies_, troops_, attributes_, states_;
  std::set<int> sold_;
};

}  // namespace battlesim::rpg2k
