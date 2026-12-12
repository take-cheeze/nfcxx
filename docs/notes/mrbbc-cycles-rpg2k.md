# Circular references in the rpg2k runtime

Status: analysis of `rpg-maker-clone` at `77bb0026a` (the rpg2k gems and their runtime). It answers "what circular
references does rpg2k create, and which would a reference-counting runtime leak?" It is not a change to the runtime.

## What a cycle costs here

The mrbbc collector is mark-and-sweep, so every cycle below is freed when its last outside reference goes (see
`mrbbc-weakref.md`). The cycles matter only for reference counting, which the runtime does not have yet: there, a cycle
keeps all of its objects alive until something breaks it, and nothing does. So the list below is the set of places a
reference-counted build would leak, and how much each leak holds.

## The cycles

Paths are from the root of `take-cheeze/rpg-maker-clone` (rpg2k in `mruby-rpg2k/mrblib`, the save-data classes in `mruby-lcf/mrblib`).

1. **Scene::Map <-> its adapters** (`scene/base.rb:492` MapWorld, `:563` VehicleWorld; built at `scene/map.rb:618` and
   `:628`). The map scene holds `@world` and `@vehicle_worlds` (one per vehicle type, three), and each adapter holds
   `@scene = scene`. That is 4 back-edges per map scene. The adapters are created in `#transition`, which runs for each
   map load. The map scene is dropped when the game returns to the title (`main.rb:913`) or a game over replaces it
   (`:924`), or when a save is loaded (`:985`, `:1321` build a fresh `Scene::Map`). **This is the largest leak**: every
   such change would keep the whole map scene (its tiles, events, caches and state) alive.
   Note that a map transition that rebuilds the adapters inside one scene does not leak: the old adapters are no
   longer held and free normally. The cycle exists only while the map scene is alive.

2. **Scene::Map <-> Scene::Battle** while a battle runs (`scene/map.rb:7936`, `:7938`). The battle holds `@map_scene`
   (`scene/battle.rb:143`) and the map holds `@battle`. The map clears `@battle` at the end of the fight (`map.rb:7956`).
   The cycle is short and ends when the fight ends, so it leaks only if a fight is abandoned without that clear. Worth
   checking the exception paths (the clear is one statement).

3. **Scene base back-edge to the runtime** (`scene/base.rb:19`: `@parent = parent`). Every scene holds the one `RPG2k`
   object, and `RPG2k` holds the scene stack (`main.rb:735`, `push` at `:871`). This is a cycle while a scene is on the
   stack, but it is broken when the scene is popped (`:880`), and `RPG2k` lives for the whole program. Not a leak.

4. **Save-data records, parent <-> child** (`mruby-lcf/mrblib/save_typed.rb:78`, `:86`: `child.save_link(self, id)` stores
   `@owner` in the child record). A nested record (an Array1D's table, a field of a struct) points to the record it was
   read from, and that record holds the child. Every nested record of a loaded save is in such a cycle, and the whole
   save tree stays alive until it is dropped. The link is there so that a typed write into the child reaches the parent
   (`save_typed_setters.rb`): an edit to the child alone would not be written out.

5. **Closures in ivars**: none found in the rpg2k, rgss, wolf or rpgu2u gems. Two lambdas exist in renpy
   (`mruby-renpy/mrblib/expr.rb:3391`, `runtime.rb:1418`), and they do not capture the scene.

6. **Other owner links that are not cycles.** `mruby-wolf/mrblib/runtime.rb:179` and `mruby-rpgu2u/mrblib/runtime.rb:84`
   hold `@map`, and the map does not hold them back. `mruby-renpy/mrblib/native_py.rb:90` holds `@scene`, which is not
   held back either.

## Ranking

| # | Cycle | Back-edges | Lifetime | Leak under RC |
|---|-------|-----------|----------|---------------|
| 1 | Scene::Map <-> adapters | 4 per map scene | the map scene | the whole map scene, per title return, game over or load |
| 4 | save records | one per nested record | the save tree | the save tree, per load |
| 2 | Map <-> Battle | 2 | one fight | only if a fight is abandoned |
| 3 | scenes <-> RPG2k | 1 per scene | the program | none (broken on pop) |

## Ways to break each one

- **1 (the map scene):** the adapters do not need the scene as an ivar. Pass `self` to each query
  (`passable?(character, dir)` could take the scene as a parameter), so the adapters hold nothing back. The cheaper
  alternative is a WeakRef from each adapter to the scene: the scene is always alive while its adapters are used, so a
  dead reference should never be read. The WeakRef route needs the weak read to be cheap on the walk path, since
  `passable?` runs per move step. Passing the scene is the better choice for this one.
2. **Map <-> Battle:** no change needed while the clear at `map.rb:7956` runs on every exit. Add a test for an
   abandoned fight if RC lands.
3. **Scene <-> RPG2k:** none needed.
4. **Save records:** the owner link is needed only for writes. A WeakRef from child to owner would make a write into a
   child whose parent was dropped silently lost, and that case does occur (a record read out of a save and kept after
   the save is replaced). The safe change is to keep the owner link strong and have the save tree drop its owner link
   when the save is replaced (the load's `check!` pass could clear the links of an old tree). This needs a test that a
   replaced save's records free.

## What this means for WeakRef

Of the cycles above, the WeakRef would only help with 4 (and 1 if the adapters used WeakRef rather than parameters),
and in both cases the better fix is to remove the back-edge. So for rpg2k, WeakRef is a fallback, not the main tool.
The rest of the work is the reference-counting runtime itself, which none of these cycles can avoid.

## Status (2026-12-12)

- **1 (Scene::Map <-> adapters): fixed** in rpg-maker-clone `72a96b2be`. The scene no longer stores its MapWorld and
  VehicleWorld adapters; #map_world and #vehicle_world build them per use. scripts/rpg2k/scene_check.rb passes with the
  same 1070 checks.
- **4 (save records): not a cycle.** The parent record never stores its child: `Record#table` and `#rows` return a
  fresh child that holds `@owner`, a one-way link. A child keeps its parent alive while held, but nothing points back,
  so the tree frees as soon as the child is dropped. No change is needed. The earlier analysis assumed a parent-to-child
  edge that the code does not have.
- **2 and 3:** unchanged; see above.

## Open

- The runtime has no freeing by reference count yet. Counts exist as a verifier-only mode (walking pool, value size 8);
  roots are not counted, so nothing is freed at zero (see `docs/notes/mrbbc-cycles-rpg2k.md`, Status).
- `ObjectSpace::WeakMap` is not built; no rpg2k code needs it.
- The WeakRef delegation (forwarding other methods to the target) is not built; no rpg2k code uses `WeakRef` at all.
