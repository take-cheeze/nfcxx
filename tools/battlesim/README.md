# battlesim: battle simulators for playouts

Plain C++17 headers, no dependencies. A model is a small copyable state with its own dice, so a search can play thousands of
battles to the end from any decision, as Go programs do.

| file | what |
|---|---|
| `search.hpp` | the model interface, flat Monte Carlo (successive halving, common random numbers), open-loop MCTS with priors |
| `rpg2k.hpp` | RPG Maker 2000's default battle system |
| `rpg2k_ldb.hpp` | battles of a real project: reads `RPG_RT.ldb`, and the maps for what shops sell |
| `rpg2k.rb`, `rpg2k_bench.cpp` | the same model in Ruby, and the C++ program it is timed against |
| `nightreign.hpp` | Elden Ring Nightreign: `Fight` (events in milliseconds) and `Expedition` (a route under the clock) |
| `*_main.cpp` | demos: players of different strength compared, one battle or route as a log |

```
c++ -std=c++17 -O2 tools/battlesim/rpg2k_main.cpp -o rpg2k -pthread && ./rpg2k --battles 60 --playouts 800
c++ -std=c++17 -O2 tools/battlesim/nightreign_main.cpp -o nightreign -pthread && ./nightreign 300 400
./rpg2k --game DIR --level 20 --gear 3000              # every troop of a project, by the greedy rule
./rpg2k --game DIR --level 20 --gear 3000 --troop 61   # one troop, by every player
tests/battlesim/run.sh
```

## RPG Maker 2000

Rules follow RPG_RT as EasyRPG Player (commit 49822362) documents them; the code is new. Modelled: normal attacks and skills with
their integer rounding, hit chance with agility, criticals, variance, attribute and state ranks, defending, charging, state
priorities / restrictions / release, stat changes, absorption, items, turn order, escape, and the enemies' rated action lists.
Not modelled: battle events, transformation and hidden enemies, attribute rank shifts, switch skills, first strike.
`sample()` is a made-up battle.

`--game DIR` takes the battles of a project (RPG Maker 2000, not 2003; names in code page 932). `--level` sets the party's level, `--actors` its
members, and `--gear PRICE` gives each the best equipment that a shop of the game sells up to that price, and the party three of each best
medicine. What a troop has and the model does not (battle events above all, which can change a boss completely) is printed as a note, or
as `*` in the list of troops. It was tried on Nepheshel 2.06; no game's data is in this repository, the tests write a database of their own.

One decision is one member's command. The enemies' choice and the dice are the environment.

What the measurements taught (sample battle):

- Playouts must play well. With a careless playout policy (softmax temperature 0.25) MCTS lost to the plain greedy rule.
- Flat Monte Carlo needs many samples to tell a dozen similar actions apart: it is worse than the rule at 400 playouts per
  decision and better at 1600. The rule as a prior makes MCTS better than the rule from 300 on.

## Nightreign

**The fight numbers are mostly guesses.** Compare choices; do not read the win rates as the game's. In the source, SOURCED marks:

| number | from |
|---|---|
| level cap 15, runes per level (513,115 in all); HP and stamina of Wylder, Guardian and Ironeye at every level | [Eldenpedia](https://eldenring.wiki.gg/wiki/Nightreign:Level) |
| Sixth Sense; ultimates: nobody is hit during one, 90 revival HP (Wylder, Ironeye) or everybody up (Guardian); the weak point's 10 % | Eldenpedia, the characters' pages |
| revive gauge 40 / 90 / 240, its refill, half health on revival, 15 s by day, a bar forgiven after 3 minutes | [Eldenpedia](https://eldenring.wiki.gg/wiki/Near-Death_Gauge) |
| death: one level at most, the runes stay behind until the next death; weapon tiers need level 3 / 7 / 10; one revival a night alone | Eldenpedia |
| day: circles close 4:30-7:30 and from 11:00 (their end, 14:00, is one player's timing) | Eldenpedia, Mobalytics |
| Gladius: holy damage negation -35 % | [Eldenpedia](https://eldenring.wiki.gg/wiki/Gladius,_Beast_of_Night) |
| Gladius: 11,328 HP alone, 33,984 for three | one guide, as a search excerpt |

The wiki has no numbers for moves, timings, damage or stance: these, the map and the rewards are ASSUMED. To make it real, replace
`gladius()`, the rest of `Character` and `kTier` with measured data.

`Fight` jumps from event to event. The person at the pad is part of the model (`Skill`: reaction, dodge timing, greed); a
search over perfect inputs would only find that nobody ever gets hit. Distance is a fixed role (melee or ranged), there is no
geometry, no status build-up, and of the skills only the weak point (taken as always there).

`FightTable` plays every foe at every level, weapon tier and flask count once (a fraction of a second) and keeps whole outcomes, so
long fights stay paired with many flasks used. `Expedition` draws from it: an expedition is some dozens of steps. The party moves as
one and shares a level. The last fight counts by its chance to win, not by a dice roll, which removes most of the noise.

## In Ruby

`rpg2k.rb` is `rpg2k.hpp` statement for statement, and the test compares a checksum over every battle's turns, HP and result. Playouts of
the sample battle per second, one core of the same machine (gcc 13 -O2, CRuby 3.3.6 without a JIT):

| | per second | slower than C++ |
|---|---|---|
| C++ | 36,800 | 1 |
| mrbbc through C and gcc -O2 (`MRBBC_BACKEND=c`, which host builds no longer have) | 2,730 | 13 |
| mrbbc, the default code generator (what `scripts/mrbbc-run` does) | 1,620 | 23 |
| CRuby | 500 | 73 |

About 83 % of the compiled program's instructions (4.4 million a battle with gcc, against 0.3 million for the C++) are in the compiled methods
themselves and the rest in the runtime: the cost is tag checks, overflow checks and values kept in the frame's memory, not allocation, and no method
stands out. A battle makes 16,000 method calls; their frames are about 8 % of the instructions. Both sides use xorshift32 here: the splitmix64
of the C++ programs multiplies 64-bit words, which leave the fixnum range.

```
c++ -std=c++17 -O2 -DBATTLESIM_XORSHIFT32 tools/battlesim/rpg2k_bench.cpp -o bench && ./bench 60000
MRBBC_RUN=mrbbc scripts/mrbbc-run tools/battlesim/rpg2k.rb 6000
```
