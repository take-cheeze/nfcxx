# The world dump: a program's world after its boot, in mrbgem layers

A Ruby program builds its world when it starts. Its top level and its class bodies define the classes and modules, mix
modules in, set constants, and define methods. Some of those methods come from code that runs, such as `define_method`
in a loop, `alias_method`, `attr_*` with computed names, or a `send` of a computed name. A compiler that reads only the
bytecode has to assume any of it could happen. The world dump records what did happen. The program runs until its entry
method starts (the method its host calls, such as `Game#main_loop`), and at that moment the runtime writes its object
model as JSON. A compiler can then compile against that world, starting from the entry.

The dump is a description, not an image: nothing restores it. The compiled program still runs its boot. The dump only
tells the compiler what that boot builds. The [world image](mrbbc-world-image.md) is the restorable form. It is taken at
the same point, and the program starts from it without running its boot.

## Layers

The world is a stack of layers. Each one lists what it adds to the layers below it:

| layer | what it has | made by |
|---|---|---|
| `core` | mruby's core classes (with their ancestors) and methods | `mrbbc_lower --dump-layer=core` |
| one per gem of the build | the classes and methods the gem adds, and the gems it depends on | `mrbbc_lower --dump-layer=GEM` |
| `app` | what the program's boot made: its classes and modules, the builtin classes it reopened, constants, methods, and the methods the boot ran | the runtime, when the entry starts |

The core and gem layers come from mrbbc's gem table (`tools/mrbbc/mrbbc_gem_layers.inc`; see the "mrbgem layers"
section of [mrbbc-pathb.md](mrbbc-pathb.md)). They don't depend on the program, so they are made once and cached under
the digest of the table. Every program then reuses them. Each layer records:
- the digest of its own content;
- its base: the layers it stands on, each with its digest. A gem stands on `core` and on its dependencies.

A build's gems are those `--gems` / `--without-gem` keep, as `mrbbc_lower --list-gems` lists them. A removed gem has no
layer: it appears under `removed_gems`, and its classes appear in the app layer's `gems.hidden_constants`.

## Taking a dump

```sh
bundle exec ruby scripts/mrbbc-world-dump.rb game.rb -o world/ --entry 'Game#main_loop' [--without-gem=time] [-- ARGS...]
```

The script works in these steps:
1. It compiles the script with `mrbc_rb` and lowers it with `mrbbc_lower`.
2. It runs the program in nfcast-rb ([nfcast-rb.md](nfcast-rb.md)) with `MRBBC_WORLD_DUMP` set. The program's output
   is its own.
3. The interpreter reports each method body it starts. The runtime records the ones the boot ran.
4. When the entry starts, the runtime writes `app.json` and the program ends.

For the entry:
- `Owner#name` is an instance method.
- `Owner.name` is a singleton method.
- A bare `name` is a method of Object.
- Without `--entry`, the dump is taken at exit.
- If the entry is never called, the dump is taken at exit with `"entry_reached": false`, and the script warns.

The program runs interpreted, with the compiled tier off, because the interpreter is what sees every method start. A
call the lowering makes directly (`mrb_mN`) bypasses the runtime's lookup, but not the interpreter.

`world/` then holds:
- `layers/core.json`, `layers/GEM.json`: the lower layers, copied from the cache (`MRBBC_WORLD_CACHE`, default
  `~/.cache/nfcxx-mrbbc-world`).
- `app.json`: the runtime's dump. A class's methods and constants are listed newest first, as the runtime keeps them.
- `world.json`: the stack merged. Every class has the layer that defined it and those that reopened it
  (`reopened_in`). Every method and constant is tagged with its `layer`, and the app's are in definition order. It also
  holds the stack with its digests, the removed gems, the entry, and the methods the boot ran (`entered`).

The tools are `MRBC`, `MRBBC_LOWER` and `NFCAST_RB`. When the last two are unset, the script builds them into the
cache, keyed by the digest of their sources.

### What the app layer says

For each class or module:
- `name`;
- `kind`;
- `builtin`: a builtin class the program added to;
- `super`;
- `includes`, `prepends` and `extends`;
- `struct_members` / `data_members`, for a Struct or Data class;
- `methods` and `singleton_methods`;
- `constants` and `singleton_constants`.

For each method:
- `name`;
- `id`: the method's number, the `N` of the lowering's `mrb_mN`;
- `min`, `max` and `kw`: its arity;
- `visibility`;
- `body`, one of:
  - `method`: a `def`;
  - `alias`: `alias` / `alias_method`, with `body_name` and `body_owner`, the body's own name;
  - `define_method`: with `defined_as`;
  - `attr`: an accessor of a run-time name, with its `ivar`;
  - `native`: a native gem's method.

For each constant:
- its value's class;
- the value itself, when it is a literal (an Integer, a Float, a Symbol, a String of up to 79 bytes, true, false or
  nil);
- `ref`, when it is a class;
- `instance_of`, when it is an object.

An anonymous class is named `#<anonymous N>`.

For the entry and each method of `entered`: the owner, the name, whether it is a singleton method, and its number.

## Compiling from the entry: bc2cpp

`BC2CPP_WORLD_DUMP=world/world.json` (or `app.json`) gives bc2cpp's main-root reachability
(`bc2cpp/tools/bc2cpp/world_dump.rb`, `main_reachability.rb`) its roots. The dump stands for a host that boots the
program and then calls the entry. Either the dump replaces a host AST manifest (`BC2CPP_MAIN_AST`), or the two are
joined. The roots are:
- the entry's name;
- the names of the methods the boot ran: a reflective send of the boot reached them;
- the names `define_method`, a run-time `attr_*` or an alias gave a body.

The pass then keeps the bodies the entry and those names reach, and removes the unregistered ones nothing reaches.

The dump also bounds the boot's reflection. A reflective send (`send`, `public_send`, `instance_eval`, ...) that no
method body holds is in the top level or a class body, so it ran during the boot and did what the dump shows. It becomes
a note, and no longer keeps every body. A reflective send inside a method body can still run after the entry, with names
the boot never saw, so it still keeps every body unless its names are literals.

A dump without an entry, or whose entry was never reached, is refused.
`bc2cpp/scripts/bc2cpp/world_dump_check.rb` checks:
- the roots;
- the refusals;
- that a boot `send` lets the pass prune;
- that a `send` in a method body does not.

### Limits

- The dump describes one boot. A boot that depends on its input (`ARGV`, `ENV`, files, the clock) can build another
  world. Take the dump with the input the compiled program will see.
- It covers what the runtime keeps in its class registry. An object's singleton methods (`def obj.x` on a non-class)
  and class-level instance variables are not listed.
- The mrbbc backend (`bc2cpp --backend=mrbbc`) lowers every irep of the program and doesn't read the dump yet.

## Tests

`tests/mrbbc/world_dump/run.sh` runs `scripts/mrbbc-world-dump.rb` on `tests/mrbbc/world_dump/app.rb` and checks:
- the boot's classes, mixins, methods, constants, Struct and reopened builtin class;
- the methods the boot ran;
- that the program stops at its entry;
- the stack, its order, digests and bases, and the removed gem;
- the layer tags of `world.json`;
- that a second program reuses the cached layers;
- a dump at exit, and an entry never called.

It runs in the mrbbc CI job.
