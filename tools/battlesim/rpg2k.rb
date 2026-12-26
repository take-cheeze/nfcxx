# The model of rpg2k.hpp in Ruby, statement for statement, to see what compiled Ruby costs (README.md, "In Ruby").
#   rpg2k.rb PLAYOUTS       prints a checksum, which rpg2k_bench prints as well, and the playouts per second
# The random numbers are xorshift32, as in rpg2k_bench: splitmix64 multiplies 64-bit words, which are bignums in Ruby.

STATES = 32
NONE, ATTACK, SKILL, ITEM, DEFEND, ESCAPE, CHARGE, SELF_DESTRUCT, IDLE, DUAL = 0, 1, 2, 3, 4, 5, 6, 7, 8, 9
ATK, DEF, SPI, AGI = 0, 1, 2, 3
ENEMY, ENEMIES, SELF, ALLY, PARTY = 0, 1, 2, 3, 4                           # Scope
FREE, DO_NOTHING, ATTACK_ENEMY, ATTACK_ALLY = 0, 1, 2, 3                    # Restriction
B_ATTACK, B_DUAL, B_DEFEND, B_OBSERVE, B_CHARGE, B_DESTRUCT, B_ESCAPE = 0, 1, 2, 3, 4, 5, 6  # Basic
ALWAYS, TURN, COUNT, HP, SP = 0, 1, 2, 3, 4                                 # When
RUNNING, VICTORY, DEFEAT, ESCAPED, TIME_UP = 0, 1, 2, 3, 4                  # Result
MAX_DAMAGE, MAX_STAT, MAX_TURNS = 999, 9999, 100

class Rng
  def initialize(seed) = @x = ((seed * 2654435761) & 0xffffffff) | 1
  def step
    x = @x
    x ^= (x << 13) & 0xffffffff
    x ^= x >> 17
    x ^= (x << 5) & 0xffffffff
    @x = x
  end
  def range(lo, hi) = lo + ((step * (hi - lo + 1)) >> 32)
  def percent(p) = range(0, 99) < p
  def unit = step * (1.0 / 4294967296.0)
end

class Attribute
  attr_accessor :magical, :rate
  def initialize(magical) = (@magical = magical; @rate = [300, 200, 100, 50, 0])
end

class StateDef
  attr_accessor :priority, :restriction, :hold_turns, :auto_release, :release_by_damage, :hit_ratio, :hp_lose, :hp_lose_pct, :sp_lose,
                :sp_lose_pct, :halves, :doubles, :seal_physical, :seal_magical, :rate
  def initialize
    @priority = 50
    @restriction = FREE
    @hold_turns = @auto_release = @release_by_damage = 0
    @hit_ratio = 100
    @hp_lose = @hp_lose_pct = @sp_lose = @sp_lose_pct = @halves = @doubles = 0
    @seal_physical = @seal_magical = 99
    @rate = [100, 80, 60, 30, 0]
  end
end

class Skill
  attr_accessor :scope, :sp, :power, :physical, :magical, :variance, :hit, :physical_miss, :hp_effect, :sp_effect, :absorb,
                :ignore_defense, :stats, :attributes, :states, :offensive
  def initialize(scope, sp, power, physical, magical, attributes)
    @scope = scope
    @sp = sp
    @power = power
    @physical = physical
    @magical = magical
    @attributes = attributes
    @variance = 4
    @hit = 100
    @physical_miss = false
    @hp_effect = true
    @sp_effect = false
    @absorb = false
    @ignore_defense = false
    @stats = 0
    @states = 0
    @offensive = scope == ENEMY || scope == ENEMIES
  end
end

class Item
  attr_accessor :hp, :hp_pct, :sp, :sp_pct, :cures, :ko_only, :all
  def initialize
    @hp = @hp_pct = @sp = @sp_pct = @cures = 0
    @ko_only = false
    @all = false
  end
end

class EnemyAction
  attr_accessor :basic, :skill, :rating, :on, :a, :b
  def initialize(basic, skill, rating, on, a, b)
    @basic = basic
    @skill = skill
    @rating = rating
    @on = on
    @a = a
    @b = b
  end
end

class UnitDef
  attr_accessor :hp, :sp, :stat, :hit, :crit_permille, :attribute_rank, :state_rank, :state_guard, :skills, :weapon_attributes,
                :weapon_states, :weapon_state_chance, :dual_attack, :attack_all, :preemptive, :ignores_evasion, :evasion_up,
                :prevents_critical, :strong_defense, :half_sp, :actions
  def initialize(hp, sp, stat, skills)
    @hp = hp
    @sp = sp
    @stat = stat
    @skills = skills
    @hit = 90
    @crit_permille = 33
    @attribute_rank = Array.new(64, 2)
    @state_rank = Array.new(STATES, 2)
    @state_guard = Array.new(STATES, 0)
    @weapon_attributes = @weapon_states = @weapon_state_chance = 0
    @dual_attack = false
    @attack_all = false
    @preemptive = false
    @ignores_evasion = false
    @evasion_up = false
    @prevents_critical = false
    @strong_defense = false
    @half_sp = false
    @actions = []
  end
end

class Database
  attr_accessor :attributes, :states, :skills, :items, :unit, :party, :enemies, :item_count, :allow_escape
end

class Unit
  attr_accessor :hp, :sp, :mod, :state, :mask, :present, :defending, :charged
  def initialize
    @hp = 0
    @sp = 0
    @mod = [0, 0, 0, 0]
    @state = Array.new(STATES, 0)
    @mask = 0
    @present = false
    @defending = false
    @charged = false
  end
  def alive = @present && (@mask & 1) == 0
  def dead = (@mask & 1) != 0
end

class State
  attr_accessor :rng, :unit, :command, :items, :cursor, :turn, :escape_chance, :result
  def initialize(seed, items)
    @rng = Rng.new(seed)
    @unit = Array.new(12) { Unit.new }
    @command = Array.new(12, NONE)
    @items = items
    @cursor = 0
    @turn = 0
    @escape_chance = 0
    @result = RUNNING
  end
end

class Game
  def initialize(db, noise)
    @db = db
    @noise = noise
    @party = db.party
    @last = 4 + db.enemies  # one past the last enemy
    @units = db.unit
    @states = db.states
    @skills = db.skills
    @items = db.items
    @attributes = db.attributes
  end

  def start(seed)
    s = State.new(seed, @db.item_count.dup)
    party = 0
    enemy = 0
    u = 0
    while u < @last
      if u < @party || u >= 4
        d = @units[u]
        x = s.unit[u]
        x.present = true
        x.hp = d.hp
        x.sp = d.sp
        if u < 4 then party += d.stat[AGI] else enemy += d.stat[AGI] end
      end
      u += 1
    end
    s.escape_chance = clamp(150 - (100.0 * (enemy / @db.enemies) / (party / @party)).round, 0, 100)
    advance(s)
    s
  end

  def terminal(s) = s.result != RUNNING

  def clamp(x, lo, hi) = x < lo ? lo : x > hi ? hi : x
  def max(a, b) = a > b ? a : b
  def min(a, b) = a < b ? a : b

  def legal(s)
    out = []
    me = s.cursor
    t = 4
    while t < @last
      out << (ATTACK | t << 12) if s.unit[t].alive
      t += 1
    end
    list = @units[me].skills
    n = 0
    while n < list.size
      id = list[n]
      n += 1
      next unless skill_usable(s, me, id)
      k = @skills[id]
      code = SKILL | id << 4
      case k.scope
      when ENEMY
        t = 4
        while t < @last
          out << (code | t << 12) if s.unit[t].alive
          t += 1
        end
      when ALLY
        t = 0
        while t < @party
          out << (code | t << 12) if useful(s, k, t)
          t += 1
        end
      when ENEMIES then out << code
      when SELF then out << (code | me << 12) if useful(s, k, me)
      else
        any = false
        t = 0
        while t < @party
          any = true if useful(s, k, t)
          t += 1
        end
        out << (code | me << 12) if any
      end
    end
    i = 0
    while i < @items.size
      asked = 0
      u = 0
      while u < me
        c = s.command[u]
        asked += 1 if (c & 15) == ITEM && (c >> 4 & 255) == i
        u += 1
      end
      if s.items[i] > asked
        it = @items[i]
        t = 0
        while t < @party
          if item_useful(s, it, t)
            out << (ITEM | i << 4 | t << 12)
            break if it.all
          end
          t += 1
        end
      end
      i += 1
    end
    out << DEFEND
    out << ESCAPE if @db.allow_escape && me == first_controllable(s)
    out
  end

  def apply(s, action)
    if (action & 15) == ESCAPE
      if s.rng.percent(s.escape_chance)
        s.result = ESCAPED
        return
      end
      s.escape_chance += 10
      u = 0
      while u < 4
        s.command[u] = NONE
        u += 1
      end
      resolve(s, false)
      s.cursor = 0
    else
      s.command[s.cursor] = action
      s.unit[s.cursor].defending = (action & 15) == DEFEND
      s.cursor += 1
    end
    advance(s)
  end

  def stat(s, u, k)
    x = s.unit[u]
    v = clamp(@units[u].stat[k] + x.mod[k], 1, MAX_STAT)
    m = x.mask
    return v if m == 0
    half = 0
    twice = 0
    i = 0
    while m != 0
      if m & 1 != 0
        half |= @states[i].halves >> k & 1
        twice |= @states[i].doubles >> k & 1
      end
      m >>= 1
      i += 1
    end
    return v if half == twice
    twice != 0 ? v * 2 : max(1, v / 2)
  end

  def restriction(x)
    m = x.mask
    return FREE if m == 0
    return DO_NOTHING if m & 1 != 0
    r = FREE
    i = 0
    while m != 0
      if m & 1 != 0
        y = @states[i].restriction
        r = y if r != DO_NOTHING && y != FREE && (y == DO_NOTHING || y == ATTACK_ENEMY || r == FREE)
      end
      m >>= 1
      i += 1
    end
    r
  end

  def attack_hit(s, a, t) = physical_hit(s, a, t, @units[a].hit)

  def physical_hit(s, a, t, hit)
    return 100 if restriction(s.unit[t]) == DO_NOTHING
    ratio = 100
    m = s.unit[a].mask
    i = 0
    while m != 0
      ratio = min(ratio, @states[i].hit_ratio) if m & 1 != 0
      m >>= 1
      i += 1
    end
    hit = hit * ratio / 100
    return hit if @units[a].ignores_evasion
    from = stat(s, a, AGI)
    to = stat(s, t, AGI)
    hit = (100 - (100 - hit) * (1.0 + (to * 1.0 / from - 1.0) / 2.0)).to_i
    @units[t].evasion_up ? hit - 25 : hit
  end

  def skill_hit(s, a, t, k) = k.physical_miss && k.offensive ? physical_hit(s, a, t, k.hit) : k.hit

  def attack_base(s, a, t, critical, charged)
    d = max(0, stat(s, a, ATK) / 2 - stat(s, t, DEF) / 4)
    d = attributes(d, t, @units[a].weapon_attributes)
    critical ? d * 3 : charged ? d * 2 : d
  end

  def skill_base(s, a, t, k)
    e = k.power + k.physical * stat(s, a, ATK) / 20 + k.magical * stat(s, a, SPI) / 40
    e -= k.physical * stat(s, t, DEF) / 40 + k.magical * stat(s, t, SPI) / 80 if k.offensive && !k.ignore_defense
    attributes(max(0, e), t, k.attributes)
  end

  def attributes(effect, t, set)
    physical = -1
    magical = -1
    i = 0
    while set != 0
      if set & 1 != 0
        a = @attributes[i]
        r = a.rate[@units[t].attribute_rank[i]]
        if a.magical then magical = max(magical, r) else physical = max(physical, r) end
      end
      set >>= 1
      i += 1
    end
    effect = physical * effect / 100 if physical >= 0
    effect = magical * effect / 100 if magical >= 0
    effect
  end

  def vary(rng, base, variance)
    return base if variance <= 0 || base <= 0
    adj = max(1, variance * base / 10)
    base + rng.range(0, adj) - adj / 2
  end

  def defended(s, t, d) = s.unit[t].defending ? d / (@units[t].strong_defense ? 4 : 2) : d
  def skill_cost(u, k) = @units[u].half_sp ? (k.sp + 1) / 2 : k.sp

  def random_alive(s, party)
    from = party ? 0 : 4
    to = party ? @party : @last
    n = 0
    u = from
    while u < to
      n += 1 if s.unit[u].alive
      u += 1
    end
    return -1 if n == 0
    pick = s.rng.range(0, n - 1)
    u = from
    while true
      if s.unit[u].alive
        return u if pick == 0
        pick -= 1
      end
      u += 1
    end
  end

  def first_controllable(s)
    u = 0
    while u < @party
      return u if s.unit[u].alive && restriction(s.unit[u]) == FREE
      u += 1
    end
    -1
  end

  def skill_usable(s, u, id)
    k = @skills[id]
    return false if skill_cost(u, k) > s.unit[u].sp
    m = s.unit[u].mask
    i = 0
    while m != 0
      return false if m & 1 != 0 && (k.physical >= @states[i].seal_physical || k.magical >= @states[i].seal_magical)
      m >>= 1
      i += 1
    end
    true
  end

  def skill_reaches(s, k, t)
    x = s.unit[t]
    x.present && (!x.dead || (!k.offensive && k.states & 1 != 0))
  end

  def useful(s, k, t)
    x = s.unit[t]
    return false unless skill_reaches(s, k, t)
    return true if x.dead
    return true if k.stats != 0 || (k.hp_effect && x.hp < @units[t].hp) || (k.sp_effect && x.sp < @units[t].sp)
    x.mask & k.states & ~1 != 0
  end

  def item_useful(s, it, t)
    x = s.unit[t]
    return it.cures & 1 != 0 if x.dead
    return false if it.ko_only
    d = @units[t]
    ((it.hp != 0 || it.hp_pct != 0) && x.hp < d.hp) || ((it.sp != 0 || it.sp_pct != 0) && x.sp < d.sp) || x.mask & it.cures != 0
  end

  # --- changes to a unit ---

  def add_state(s, t, i)
    x = s.unit[t]
    if i == 0
      x.mask = 1
      x.hp = 0
      x.mod.fill(0)
      x.state.fill(0)
      x.state[0] = 1
      x.defending = false
      x.charged = false
      s.command[t] = NONE
      return
    end
    x.state[i] = 1
    x.mask |= 1 << i
    top = 0
    m = x.mask
    j = 0
    while m != 0
      top = max(top, @states[j].priority) if m & 1 != 0
      m >>= 1
      j += 1
    end
    m = x.mask
    j = 0
    while m != 0
      if m & 1 != 0 && @states[j].priority <= top - 10
        x.state[j] = 0
        x.mask &= ~(1 << j)
      end
      m >>= 1
      j += 1
    end
    if restriction(x) != FREE
      x.defending = false
      x.charged = false
      s.command[t] = NONE
    end
    c = s.command[t]
    if (c & 15) == SKILL && !skill_usable(s, t, c >> 4 & 255)
      x.charged = false
      s.command[t] = NONE
    end
  end

  def remove_state(s, t, i)
    x = s.unit[t]
    before = restriction(x)
    x.state[i] = 0
    x.mask &= ~(1 << i)
    x.hp = 1 if i == 0
    s.command[t] = NONE if restriction(x) != before
  end

  def change_hp(s, t, by, lethal)
    x = s.unit[t]
    return 0 if x.dead
    was = x.hp
    now = clamp(was + by, lethal ? 0 : 1, @units[t].hp)
    x.hp = now
    add_state(s, t, 0) if now == 0
    now - was
  end

  def change_sp(s, t, by)
    x = s.unit[t]
    was = x.sp
    x.sp = clamp(was + by, 0, @units[t].sp)
    x.sp - was
  end

  def shake_states(s, t, physical)
    return if physical <= 0
    m = s.unit[t].mask
    i = 0
    while m != 0
      if m & 1 != 0
        p = @states[i].release_by_damage * physical / 100
        remove_state(s, t, i) if i != 0 && p > 0 && s.rng.percent(p)
      end
      m >>= 1
      i += 1
    end
  end

  def state_chance(t, i) = @states[i].rate[@units[t].state_rank[i]] * (100 - @units[t].state_guard[i]) / 100

  # --- a turn ---

  def advance(s)
    until terminal(s)
      while s.cursor < @party
        c = s.cursor
        x = s.unit[c]
        if !x.alive
          s.command[c] = NONE
        else
          r = restriction(x)
          return if r == FREE
          x.defending = false
          t = r == DO_NOTHING ? -1 : random_alive(s, r == ATTACK_ALLY)
          s.command[c] = t < 0 ? NONE : ATTACK | t << 12
        end
        s.cursor += 1
      end
      resolve(s, true)
      s.cursor = 0
    end
  end

  def resolve(s, party_acts)
    s.turn += 1
    u = 4
    while u < @last
      if s.unit[u].alive
        s.command[u] = enemy_command(s, u)
        s.unit[u].defending = (s.command[u] & 15) == DEFEND
      end
      u += 1
    end
    order = []
    speed = []
    u = party_acts ? 0 : 4
    while u < 12
      if s.unit[u].alive
        agi = stat(s, u, AGI)
        v = agi + s.rng.range(0, agi / 4 + 3)
        v += 9999 if (s.command[u] & 15) == ATTACK && @units[u].preemptive
        at = order.size
        order << u
        speed << v
        while at > 0 && speed[at - 1] < v
          speed[at] = speed[at - 1]
          order[at] = order[at - 1]
          at -= 1
        end
        speed[at] = v
        order[at] = u
      end
      u += 1
    end
    i = 0
    while i < order.size && !terminal(s)
      u = order[i]
      i += 1
      next unless s.unit[u].alive
      pass_states(s, u)
      act(s, u)
      check_end(s)
    end
    s.result = TIME_UP if !terminal(s) && s.turn >= MAX_TURNS
  end

  def check_end(s)
    party = false
    enemy = false
    u = 0
    while u < 12
      if s.unit[u].alive
        if u < 4 then party = true else enemy = true end
      end
      u += 1
    end
    if !party then s.result = DEFEAT
    elsif !enemy then s.result = VICTORY
    end
  end

  def pass_states(s, u)
    x = s.unit[u]
    m = x.mask
    return if m == 0
    i = 0
    while m != 0
      if m & 1 != 0
        if x.state[i] > @states[i].hold_turns && s.rng.percent(@states[i].auto_release) then remove_state(s, u, i)
        elsif x.state[i] < 255 then x.state[i] += 1
        end
      end
      m >>= 1
      i += 1
    end
    m = x.mask
    i = 0
    while m != 0
      if m & 1 != 0
        d = @states[i]
        hp = d.hp_lose + @units[u].hp * d.hp_lose_pct / 100
        sp = d.sp_lose + @units[u].sp * d.sp_lose_pct / 100
        change_hp(s, u, -hp, false) if hp != 0
        change_sp(s, u, -sp) if sp != 0
      end
      m >>= 1
      i += 1
    end
  end

  def retarget(s, t)
    from = t < 4 ? 0 : 4
    n = t < 4 ? @party : @last - 4
    i = 0
    while i < n
      x = from + (t - from + i) % n
      return x if s.unit[x].alive
      i += 1
    end
    -1
  end

  def act(s, u)
    a = s.command[u]
    kind = a & 15
    return if kind == NONE
    x = s.unit[u]
    charged = x.charged
    x.charged = false
    target = a >> 12 & 15
    case kind
    when ATTACK, DUAL
      d = @units[u]
      hits = kind == DUAL || d.dual_attack ? 2 : 1
      if d.attack_all
        t = target < 4 ? 0 : 4
        to = target < 4 ? @party : @last
        while t < to
          strikes(s, u, t, charged, hits) if s.unit[t].alive
          t += 1
        end
      else
        t = retarget(s, target)
        strikes(s, u, t, charged, hits) if t >= 0
      end
    when SKILL then use_skill(s, u, a >> 4 & 255, target)
    when ITEM
      id = a >> 4 & 255
      it = @items[id]
      return if s.items[id] == 0
      s.items[id] -= 1
      if it.all
        t = 0
        while t < @party
          use_item(s, it, t)
          t += 1
        end
      else use_item(s, it, target)
      end
    when CHARGE then x.charged = true
    when SELF_DESTRUCT
      t = u < 4 ? 4 : 0
      to = u < 4 ? @last : @party
      while t < to
        if s.unit[t].alive
          d = vary(s.rng, max(0, stat(s, u, ATK) - stat(s, t, DEF) / 2), 4)
          change_hp(s, t, -min(defended(s, t, d), MAX_DAMAGE), true)
          shake_states(s, t, 100) if s.unit[t].alive
        end
        t += 1
      end
      x.present = false
      x.hp = 0
    when ESCAPE
      x.present = false
      x.hp = 0
    end
  end

  def strikes(s, a, t, charged, hits)
    while hits > 0 && s.unit[t].alive
      strike(s, a, t, charged)
      hits -= 1
    end
  end

  def strike(s, a, t, charged)
    return unless s.rng.percent(attack_hit(s, a, t))
    critical = (a < 4) != (t < 4) && !@units[t].prevents_critical && s.rng.range(0, 999) < @units[a].crit_permille
    d = defended(s, t, vary(s.rng, attack_base(s, a, t, critical, charged), 4))
    change_hp(s, t, -min(d, MAX_DAMAGE), true)
    return unless s.unit[t].alive
    shake_states(s, t, 100)
    m = @units[a].weapon_states
    i = 0
    while m != 0
      add_state(s, t, i) if m & 1 != 0 && s.unit[t].state[i] == 0 && s.rng.percent(@units[a].weapon_state_chance * state_chance(t, i) / 100)
      m >>= 1
      i += 1
    end
  end

  def use_skill(s, u, id, target)
    return unless skill_usable(s, u, id)
    k = @skills[id]
    change_sp(s, u, -skill_cost(u, k))
    if k.scope == SELF
      skill_on(s, u, u, k)
      return
    end
    if k.scope == ENEMIES || k.scope == PARTY
      party = (u < 4) == (k.scope == PARTY)
      t = party ? 0 : 4
      to = party ? @party : @last
      while t < to
        skill_on(s, u, t, k) if skill_reaches(s, k, t)
        t += 1
      end
      return
    end
    target = retarget(s, target) unless skill_reaches(s, k, target)
    skill_on(s, u, target, k) if target >= 0
  end

  def skill_on(s, a, t, k)
    harm = k.offensive
    x = s.unit[t]
    hit = skill_hit(s, a, t, k)
    effect = min(vary(s.rng, skill_base(s, a, t, k), k.variance), MAX_DAMAGE)
    if x.dead
      return unless s.rng.percent(hit)
      remove_state(s, t, 0)
      change_hp(s, t, (k.hp_effect ? effect : @units[t].hp * effect / 100) - 1, false) if effect > 0
      return
    end
    worked = false
    if k.hp_effect && s.rng.percent(hit)
      if !harm
        change_hp(s, t, effect, false)
        worked = true
      else
        done = -change_hp(s, t, -defended(s, t, effect), true)
        if k.absorb
          change_hp(s, a, done, true)
          worked = done > 0
        else
          worked = true
        end
        return unless x.alive
        shake_states(s, t, k.physical * 10) unless k.absorb
      end
    end
    if k.sp_effect && s.rng.percent(hit)
      moved = change_sp(s, t, harm ? -effect : effect)
      change_sp(s, a, -moved) if k.absorb
      worked = true if moved != 0
    end
    return if harm && !worked && (k.hp_effect || k.sp_effect)
    i = 0
    while i < 4
      if k.stats >> i & 1 != 0 && s.rng.percent(hit)
        base = @units[t].stat[i]
        x.mod[i] = clamp(x.mod[i] + (harm ? -effect : effect), -(base / 2), base)
      end
      i += 1
    end
    m = k.states
    i = 0
    while m != 0
      if m & 1 != 0 && (x.state[i] != 0) != harm && s.rng.percent(hit)
        if !harm then remove_state(s, t, i)
        elsif s.rng.percent(state_chance(t, i))
          add_state(s, t, i)
          return if i == 0
        end
      end
      m >>= 1
      i += 1
    end
  end

  def use_item(s, it, t)
    x = s.unit[t]
    dead = x.dead
    return if (it.ko_only && !dead) || (dead && it.cures & 1 == 0)
    m = x.mask
    i = 0
    while m != 0
      remove_state(s, t, i) if m & 1 != 0 && it.cures >> i & 1 != 0
      m >>= 1
      i += 1
    end
    d = @units[t]
    hp = it.hp_pct * d.hp / 100 + it.hp
    change_hp(s, t, dead ? hp - 1 : hp, false) if hp != 0
    change_sp(s, t, it.sp_pct * d.sp / 100 + it.sp)
  end

  # --- the enemies' choice ---

  def action_valid(s, u, a)
    return false if a.skill >= 0 && !skill_usable(s, u, a.skill)
    case a.on
    when ALWAYS then return true
    when TURN then return s.turn >= a.b && (a.a != 0 ? (s.turn - a.b) % a.a == 0 : s.turn == a.b)
    when COUNT
      v = 0
      t = 4
      while t < @last
        v += 1 if s.unit[t].alive
        t += 1
      end
    when HP then v = s.unit[u].hp * 100 / @units[u].hp
    else v = @units[u].sp != 0 ? s.unit[u].sp * 100 / @units[u].sp : 0
    end
    v >= a.a && v <= a.b
  end

  def effective(s, k, t)
    return true if k.offensive
    x = s.unit[t]
    return false unless x.present
    return k.states & 1 != 0 if x.dead
    return true if k.hp_effect || k.sp_effect || k.stats != 0
    x.mask & k.states != 0
  end

  def enemy_command(s, u)
    r = restriction(s.unit[u])
    return NONE if r == DO_NOTHING
    return ATTACK | random_alive(s, r != ATTACK_ALLY) << 12 if r != FREE || s.unit[u].charged
    list = @units[u].actions
    n = list.size
    weight = []
    top = 0
    i = 0
    while i < n
      w = action_valid(s, u, list[i]) ? list[i].rating : 0
      weight << w
      top = max(top, w)
      i += 1
    end
    sum = 0
    i = 0
    while i < n
      w = weight[i]
      w = max(0, w - top + 10) if w > 0
      if w > 0 && list[i].skill >= 0
        k = @skills[list[i].skill]
        any = k.offensive || (k.scope == SELF && effective(s, k, u))
        if !any && k.scope != SELF
          t = 4
          while t < @last
            any = true if effective(s, k, t)
            t += 1
          end
        end
        w = 0 unless any
      end
      weight[i] = w
      sum += w
      i += 1
    end
    return NONE if sum == 0
    roll = s.rng.range(0, sum - 1) - weight[0]
    pick = 0
    while roll >= 0
      pick += 1
      roll -= weight[pick]
    end
    a = list[pick]
    if a.skill >= 0
      k = @skills[a.skill]
      code = SKILL | a.skill << 4
      return code | (k.scope == ENEMY ? random_alive(s, true) : u) << 12 if k.scope != ALLY
      who = []
      t = 4
      while t < @last
        who << t if effective(s, k, t)
        t += 1
      end
      return code | who[s.rng.range(0, who.size - 1)] << 12
    end
    case a.basic
    when B_ATTACK then ATTACK | random_alive(s, true) << 12
    when B_DUAL then DUAL | random_alive(s, true) << 12
    when B_DEFEND then DEFEND
    when B_CHARGE then CHARGE
    when B_DESTRUCT then SELF_DESTRUCT
    when B_ESCAPE then ESCAPE
    else IDLE
    end
  end

  # --- the playout policy ---

  def damage_worth(s, t, expected)
    hp = s.unit[t].hp
    (expected < hp ? expected : hp) / 100.0 + (expected >= hp ? 0.6 : 0.0)
  end

  def heal_worth(s, t, amount)
    hp = s.unit[t].hp
    most = @units[t].hp
    gap = (most - hp)
    (amount < gap ? amount : gap) * 1.0 / most * (hp * 3 < most ? 4.0 : hp * 2 < most ? 2.0 : 0.4)
  end

  def worth(s, me, a)
    case a & 15
    when ATTACK
      t = a >> 12 & 15
      damage_worth(s, t, (attack_base(s, me, t, false, false) * clamp(attack_hit(s, me, t), 0, 100)) / 100.0 * (@units[me].dual_attack ? 2.0 : 1.0))
    when SKILL then skill_worth(s, me, @skills[a >> 4 & 255], a >> 12 & 15)
    when ITEM then item_worth(s, @items[a >> 4 & 255], a >> 12 & 15)
    when DEFEND then s.unit[me].hp * 3 < @units[me].hp ? 0.5 : 0.05
    else -1.0
    end
  end

  def skill_worth(s, me, k, target)
    harm = k.offensive
    all = k.scope == ENEMIES || k.scope == PARTY
    w = -0.15 * skill_cost(me, k) / max(1, s.unit[me].sp)
    t = harm ? 4 : 0
    to = harm ? @last : @party
    while t < to
      if (all || t == target) && skill_reaches(s, k, t)
        x = s.unit[t]
        p = clamp(skill_hit(s, me, t, k), 0, 100) / 100.0
        if x.dead
          w += 3.0 * p
        else
          if k.hp_effect
            e = p * skill_base(s, me, t, k)
            w += harm ? damage_worth(s, t, e) : heal_worth(s, t, e)
          end
          m = k.states & ~1
          i = 0
          while m != 0
            w += harm ? 0.7 * p * state_chance(t, i) / 100.0 : 0.7 if m & 1 != 0 && (x.state[i] != 0) != harm
            m >>= 1
            i += 1
          end
          if k.stats != 0
            i = 0
            while i < 4
              w += 0.4 if k.stats >> i & 1 != 0 && x.mod[i].abs * 4 < @units[t].stat[i]
              i += 1
            end
          end
        end
      end
      t += 1
    end
    w
  end

  def item_worth(s, it, target)
    w = -0.1
    t = 0
    while t < @party
      if it.all || t == target
        x = s.unit[t]
        d = @units[t]
        if x.dead
          w += 3.0 if it.cures & 1 != 0
        else
          w += heal_worth(s, t, it.hp + (it.hp_pct * d.hp) / 100.0)
          m = x.mask & it.cures
          while m != 0
            w += 0.7 if m & 1 != 0
            m >>= 1
          end
          if d.sp != 0
            gain = it.sp + (it.sp_pct * d.sp) / 100.0
            gap = (d.sp - x.sp)
            w += 0.8 * (gain < gap ? gain : gap) / d.sp
          end
        end
      end
      t += 1
    end
    w
  end

  def rollout(s, rng)
    a = legal(s)
    n = a.size
    w = []
    best = 0
    i = 0
    while i < n
      x = worth(s, s.cursor, a[i])
      w << x
      best = i if x > w[best]
      i += 1
    end
    top = w[best]
    sum = 0.0
    i = 0
    while i < n
      x = (w[i] - top) / @noise
      x = x < -30.0 ? 0.0 : Math.exp(x)
      w[i] = x
      sum += x
      i += 1
    end
    roll = rng.unit
    i = 0
    while i < n
      roll -= w[i] / sum
      return a[i] if roll < 0.0
      i += 1
    end
    a[best]
  end
end

def sample
  d = Database.new
  d.attributes = [Attribute.new(false), Attribute.new(true), Attribute.new(true), Attribute.new(true)]
  st = Array.new(5) { StateDef.new }
  st[0].priority = 100
  st[0].restriction = DO_NOTHING
  st[1].hp_lose_pct = 6
  st[1].hold_turns = 5
  st[1].auto_release = 30
  st[2].priority = 58
  st[2].restriction = DO_NOTHING
  st[2].hold_turns = 1
  st[2].auto_release = 40
  st[2].release_by_damage = 50
  st[3].priority = 55
  st[3].seal_magical = 1
  st[3].hold_turns = 2
  st[3].auto_release = 35
  st[4].priority = 52
  st[4].halves = 1 << AGI
  st[4].hold_turns = 4
  st[4].auto_release = 40
  d.states = st

  k = [Skill.new(ENEMY, 8, 20, 12, 0, 1), Skill.new(ENEMY, 7, 30, 0, 12, 2), Skill.new(ENEMIES, 14, 20, 0, 10, 4), Skill.new(ALLY, 6, 50, 0, 10, 0),
       Skill.new(PARTY, 16, 30, 0, 9, 0), Skill.new(ALLY, 18, 40, 0, 0, 0), Skill.new(ENEMIES, 10, 0, 0, 1, 0), Skill.new(PARTY, 10, 25, 0, 0, 0),
       Skill.new(ENEMIES, 0, 25, 4, 0, 0), Skill.new(ENEMY, 0, 0, 0, 1, 0), Skill.new(ALLY, 0, 70, 0, 0, 0)]
  k[0].physical_miss = true
  k[5].states = 1
  k[5].hp_effect = false
  k[5].variance = 0
  k[6].states = 4
  k[6].hp_effect = false
  k[6].hit = 80
  k[7].stats = 1 << DEF
  k[7].hp_effect = false
  k[7].variance = 1
  k[8].states = 2
  k[9].states = 8
  k[9].hp_effect = false
  k[9].hit = 90
  d.skills = k

  it = Array.new(3) { Item.new }
  it[0].hp = 120
  it[1].cures = 1
  it[1].hp_pct = 30
  it[1].ko_only = true
  it[2].sp = 30
  d.items = it
  d.item_count = [4, 1, 1]
  d.allow_escape = true

  u = [UnitDef.new(330, 60, [135, 110, 70, 80], [0, 3]), UnitDef.new(400, 30, [150, 140, 40, 55], [0, 7]),
       UnitDef.new(210, 110, [60, 70, 150, 90], [1, 2, 6]), UnitDef.new(240, 120, [70, 80, 130, 70], [3, 4, 5]),
       UnitDef.new(1700, 100, [255, 130, 90, 75], []), UnitDef.new(330, 100, [90, 80, 110, 85], []), UnitDef.new(260, 0, [170, 60, 30, 120], [])]
  u[0].weapon_attributes = 1
  u[1].weapon_attributes = 1
  u[3].half_sp = true
  u[4].attribute_rank[3] = 1
  u[4].attribute_rank[2] = 3
  u[4].state_rank[2] = 4
  u[4].actions = [EnemyAction.new(B_ATTACK, -1, 50, ALWAYS, 0, 0), EnemyAction.new(B_ATTACK, 8, 48, ALWAYS, 0, 0),
                  EnemyAction.new(B_CHARGE, -1, 49, TURN, 3, 2), EnemyAction.new(B_DUAL, -1, 52, HP, 0, 40)]
  u[5].attribute_rank[1] = 1
  u[5].actions = [EnemyAction.new(B_ATTACK, -1, 45, ALWAYS, 0, 0), EnemyAction.new(B_ATTACK, 9, 50, TURN, 2, 1), EnemyAction.new(B_ATTACK, 10, 50, TURN, 2, 2)]
  u[6].attribute_rank[1] = 1
  u[6].state_rank[2] = 1
  u[6].actions = [EnemyAction.new(B_ATTACK, -1, 50, ALWAYS, 0, 0), EnemyAction.new(B_DEFEND, -1, 44, ALWAYS, 0, 0)]
  d.unit = u
  d.party = 4
  d.enemies = 3
  d
end

playouts = (ARGV[0] || "2000").to_i
game = Game.new(sample, 0.03)
sum = 0
from = Process.clock_gettime(Process::CLOCK_MONOTONIC)
i = 0
while i < playouts
  s = game.start(i)
  policy = Rng.new(i + 1000003)
  game.apply(s, game.rollout(s, policy)) until game.terminal(s)
  sum = (sum * 31 + s.turn * 1000 + s.unit[0].hp + s.result) & 0xffffffff
  i += 1
end
took = Process.clock_gettime(Process::CLOCK_MONOTONIC) - from
puts "checksum #{sum}"
STDERR.puts "#{(playouts / took).to_i} playouts per second"
