# battlesim: battle simulators for playouts

Plain C++17 headers, no dependencies. A model is a small copyable state with its own dice, so a search can play thousands of
battles to the end from any decision, as Go programs do.

| file | what |
|---|---|
| `search.hpp` | the model interface, flat Monte Carlo (successive halving, common random numbers), open-loop MCTS with priors |
| `rpg2k.hpp` | RPG Maker 2000's default battle system |
| `nightreign.hpp` | Elden Ring Nightreign: `Fight` (events in milliseconds) and `Expedition` (a route under the clock) |
| `*_main.cpp` | demos: players of different strength compared, one battle or route as a log |

```
c++ -std=c++17 -O2 tools/battlesim/rpg2k_main.cpp -o rpg2k -pthread && ./rpg2k 60 800          # battles, playouts per decision
c++ -std=c++17 -O2 tools/battlesim/nightreign_main.cpp -o nightreign -pthread && ./nightreign 300 400
tests/battlesim/run.sh
```

## RPG Maker 2000

Rules follow RPG_RT as EasyRPG Player (commit 49822362) documents them; the code is new. Modelled: normal attacks and skills with
their integer rounding, hit chance with agility, criticals, variance, attribute and state ranks, defending, charging, state
priorities / restrictions / release, stat changes, absorption, items, turn order, escape, and the enemies' rated action lists.
Not modelled: battle events, transformation and hidden enemies, attribute rank shifts, switch skills, first strike.
`Database` has the editor's fields, but nothing reads an `RPG_RT.ldb` yet; `sample()` is a made-up battle.

One decision is one member's command. The enemies' choice and the dice are the environment.

What the measurements taught (sample battle):

- Playouts must play well. With a careless playout policy (softmax temperature 0.25) MCTS lost to the plain greedy rule.
- Flat Monte Carlo needs many samples to tell a dozen similar actions apart: it is worse than the rule at 400 playouts per
  decision and better at 1600. The rule as a prior makes MCTS better than the rule from 300 on.

## Nightreign

**The fight numbers are mostly guesses.** Compare choices; do not read the win rates as the game's. In the source, SOURCED marks:

| number | from |
|---|---|
| level cap 15, runes per level (2-5, 8, 15, the sum 513,116; others interpolated) | Shacknews, Deltia's Gaming |
| day: circles close 4:30-7:30 and 11:00-14:00 | Mobalytics (one player's timing) |
| Wylder's HP and stamina at levels 1 and 15, HP around 6 | Eldenpedia, GameWith (they disagree on level 1) |
| Gladius: 11,328 HP alone, 33,984 for three; weak to holy | one guide |
| revive gauge 40 / 90 / 240, half health on revival, about 15 s by day | Eldenpedia, GamesRadar |

They were read as search result excerpts, not on the pages. Moves, timings, damage, stance, map, rewards, and everything about
Guardian and Ironeye beyond their role are ASSUMED. To make it real, replace `gladius()`, `Character` and `kTier` with measured data.

`Fight` jumps from event to event. The person at the pad is part of the model (`Skill`: reaction, dodge timing, greed); a
search over perfect inputs would only find that nobody ever gets hit. Distance is a fixed role (melee or ranged), there is no
geometry, status build-up or skill beyond the ultimate, and a lone player has no way to get up again.

`FightTable` plays every foe at every level, weapon tier and flask count once (a fraction of a second) and keeps whole outcomes, so
long fights stay paired with many flasks used. `Expedition` draws from it: an expedition is some dozens of steps. The party moves as
one and shares a level. The last fight counts by its chance to win, not by a dice roll, which removes most of the noise.
