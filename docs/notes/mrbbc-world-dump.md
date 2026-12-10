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
bundle exec ruby scripts/mrbbc-world-dump.rb game.rb -o world/ --entry 'Game#main_loop' [--until exit] [--without-gem=time] [-- ARGS...]
```

The script works in these steps:
1. It compiles the script with `mrbc_rb` and lowers it with `mrbbc_lower`.
2. It runs the program in nfcast-rb ([nfcast-rb.md](nfcast-rb.md)) with `MRBBC_WORLD_DUMP` set. The program's output
   is its own.
3. The interpreter reports each method body it starts. The runtime records the ones the boot ran.
4. The lowering is asked for `--trace-reflection`: each reflective call site of a method body reports the name it is
   called with, and the runtime records it (see [Reflective sites](#reflective-sites)).
5. When the entry starts, the runtime writes `app.json` and the program ends. With `--until exit`
   (`MRBBC_WORLD_DUMP_UNTIL=exit`), it writes the world then but the program runs on to its end, and the trace of the
   reflective sites covers that run too.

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
`entered` stops at the entry, also under `--until exit`.

### Reflective sites

A reflective call site is a call of `send`, `__send__`, `public_send`, `method`, `public_method`, `singleton_method`,
`instance_method`, `public_instance_method` or `respond_to?` with a name argument, in a method body or in a block of
one. `mrbbc_lower --trace-reflection` makes each one call `mrbbc_world_site` before its call. The call passes the site
and the name argument: the first argument, or the first element of a splat (`public_send(*args)`). The runtime records
the names each site was called with. The list is in `mrb_lower.cpp` (`kTracedReflection`) and in bc2cpp's `world_dump.rb`
(`WorldDump::TRACED_REFLECTION`).

A site is identified by what both compilers read off the same bytecode:
- the method body: its owner, its name and whether it is a singleton method;
- `path`: the child indices from the body's irep to the irep that holds the call (`""` for the body itself, `"0"` for
  its first block);
- `pc`: the call's address in that irep;
- `sym`: the call's name.

The dump has:
- `trace`: how far the sites were traced. `"entry"` means the boot only. `"exit"` means the whole run (`--until exit`,
  or a dump taken at exit).
- `reflective_sites`: one entry per site the run reached, as
  `{id, owner, method, singleton, path, pc, sym, calls, complete, names}`. `calls` is how often the site ran, and
  `names` holds the distinct names it was called with, in first-call order. `complete` is false when the site was
  called with a name that is not a Symbol or String (or is 256 bytes or longer), or with more than 64 distinct names.
  The site then has names the list does not hold.

A site the run never reached is not listed. A call of the boot code (the top level or a class body) is not a site either,
since the dump already describes what the boot did.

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

The pass removes only the bodies it may remove (`MainReachability.prunable_keys`):
- In general, these are the bodies the build leaves out of its method tables (the table-omission proof). A registered
  name can still be called by name, so its body must be there.
- A build that keeps every method's bytecode and installs the compiled entries over it (`BC2CPP_BYTECODE_KEPT=1`) may
  leave out any body nothing reaches. Such a body still runs there, interpreted. The script world
  (`bc2cpp/tools/script_world`) is such a build.

### Trusting the trace: `BC2CPP_WORLD_TRUST_TRACE=1`

A reflective site in a method body that the dump traced (`reflective_sites`) can be bounded by the names it was called
with. bc2cpp finds the site in its own compile: the body by its owner and name, then `path`, `pc` and `sym`. A site that
does not match exactly is not found, and its send stays unbounded. So is a site whose owner and name match two bodies.
For a found site:

- With `BC2CPP_WORLD_TRUST_TRACE=1`, the traced names become the site's roots. The send is a note, not a refusal, and
  the pass prunes the bodies those names (and every other root) do not reach.
- Without it (the default), the send still keeps every body, as before. The refusal lists the traced names. The result's
  `would_prune` (`MainReachability::Result#would_prune`) lists what trusting the trace would prune. bc2cpp prints it as
  `unreachable if the world dump's trace is trusted`. `BC2CPP_MAIN_REPORT` writes it as `would_prune_if_trace_trusted`,
  together with `world_trace` and `world_trust_trace`.

Even with the opt-in, a site is not trusted, and keeps every body, when:
- the trace stopped at the entry (`"trace": "entry"`). That trace saw the boot only, and a method body's site runs mostly
  after the boot, so take the dump with `--until exit`;
- its trace is not `complete`;
- it was called with a reflective name (`send(:send, x)` dispatches again, and the second dispatch was not traced).

A site the run never reached, or a reflective call the list does not trace (`instance_eval`, `define_method`,
`methods`, `inject(:sym)`, ...), keeps every body as before.

#### Why the trace is opt-in

A trace is evidence, not a proof. It shows what one run did. Another input, a game path the run did not take, a save
file or the clock can make a site call a name the trace never saw. A body pruned that way fails at run time with a
NoMethodError (or a refusal), not at compile time. The opt-in is for a build whose trace exercises the program the way
it will run, such as a scripted play-through to the end with `--until exit`. Without the opt-in, the build stays sound:
anything not observed is retained, and the report only shows what the trace would let the pass prune.

### The trace in a build that keeps the bytecode

A build that keeps every method's bytecode (`BC2CPP_BYTECODE_KEPT=1`, the script world) needs neither the opt-in nor a
trace to prune. A body the pass leaves out still runs there, interpreted, so pruning never removes a method; it only
decides what is compiled. A reflective site in a method body is a note, not a "retain all", traced or not. When the dump
traced the site, the names it was called with become roots, whatever the trace ("entry" or "exit", complete or not), and
the bodies they reach are compiled. A name the trace missed then costs speed, not correctness: its body runs
interpreted. The note says which:
`... requires named-call roots (bytecode kept: what it calls stays callable, interpreted; the world dump's trace compiles
on_up on_down)`.

A dump without an entry, or whose entry was never reached, is refused.
`bc2cpp/scripts/bc2cpp/world_dump_check.rb` checks:
- the roots;
- the refusals;
- that a boot `send` lets the pass prune;
- that a `send` in a method body does not;
- that a traced `send` in a method body is pruned with `BC2CPP_WORLD_TRUST_TRACE=1`, keeps every body without it (and
  reports `would_prune`), and is not trusted when the trace stopped at the entry, is incomplete, saw a reflective name,
  or does not match the bytecode;
- that in a build that keeps the bytecode a `send` in a method body is a note, its traced names are roots without the
  opt-in (from a trace that stopped at the entry too), and an untraced one leaves what it may call interpreted.

### A real build: llvm-to-pathb.rb

`bc2cpp/tools/script_world/compiled_run.rb --world-dump` builds a script world from the entry:
1. It writes the program as the dump runs it (`ScriptSealedBuild.dump_program`). This is the script-world program,
   whose last statements are moved into `ScriptWorld.run`, with Ruby stand-ins for the native `ScriptWorldProbe` and a
   call of `ScriptWorld.run`, which the C main makes in the compiled build.
2. It takes the dump with `--entry ScriptWorld.run --until exit`, with the first `--bench` arguments (and stdin) as the
   program's: the world is the one at the entry, and the trace of the reflective sites covers the whole run, which the
   build uses as described above. The runner prints how many sites and names the trace has. llvm-to-pathb makes no
   reflective call, so its trace is empty; the run to its end costs about 1.5 s.
3. It gives `world.json` to both bc2cpp runs as `BC2CPP_WORLD_DUMP`.

The runner prints the main-root reachability line, the compiled methods it installs and the size of the executable.
`LLVM_PATHB_WORLD_DUMP=1 tests/bc2cpp/run_llvm_to_pathb.sh` builds `scripts/llvm-to-pathb.rb` this way. It runs the 33
cases against the interpreter and fails unless the pass prunes without a "retain all". This is a step of CI's `mrbc-rb`
job.

The numbers for `scripts/llvm-to-pathb.rb` (1,800 lines, the nfcxx LLVM IR to Path B translator), measured on the
world at pin `0fd5601` (x86-64, GCC 13):

| build | instruction sequences retained | compiled methods installed | executable | `.text` |
| --- | --- | --- | --- | --- |
| no roots (the pass does not run) | 530 of 530 | 263 | 15,591,480 B | 1,617,365 B |
| `BC2CPP_WORLD_DUMP` | 303 of 530 | 150 | 12,768,280 B (-18%) | 1,316,277 B (-19%) |
| `BC2CPP_MAIN_AST` of the C main (`scripts/bc2cpp/main_ast.rb`) | 303 of 530 | 150 | 12,768,280 B | 1,316,277 B |

All 33 cases give the same output in every build. The executable's size moves by a few KB between runs, because it
holds the build's temporary paths. The benchmark (a 4.5 MB `.ll`) takes the same time within this machine's noise: a
body the entry never reaches never runs.

What goes is the core library the program never names. The 530 instruction sequences are those of the core and gem
mrblibs (`Array#permutation`, `Hash#merge!`, `String#gsub`, `Integer#downto`, ...) as well as the script's. Every method
of the script is reached from `main`.

For this program the dump and a host AST manifest of the C main give the same roots. The main calls `ScriptWorld.run`
alone, and the boot only defines classes and methods. The dump adds no reflection to bound and no name to keep. It
reaches the same result without a C front end. It pays off on a program whose boot does run reflection: a `send` in
the top level or in a class body makes the manifest keep every body, and the dump does not (`world_dump_check.rb`).

Before `BC2CPP_BYTECODE_KEPT`, the same build with the dump retained 530 of 530. The script world has no table-omission
proof, so every registered name was a root, and nothing was pruned.

### Limits

- The dump describes one boot. A boot that depends on its input (`ARGV`, `ENV`, files, the clock) can build another
  world. Take the dump with the input the compiled program will see.
- It covers what the runtime keeps in its class registry. An object's singleton methods (`def obj.x` on a non-class)
  and class-level instance variables are not listed.
- The mrbbc backend (`bc2cpp --backend=mrbbc`) lowers every irep of the program and doesn't read the dump yet.
- The trace is the dumped run's own. Its `reflective_sites` say nothing about a run with other input (see
  [Why the trace is opt-in](#why-the-trace-is-opt-in)).
- Under `--until exit`, the trace ends when the program exits through `exit`/`atexit`. A run killed by a signal leaves
  `app.json` without its sites, and the script stops because the JSON does not parse.

## Tests

`tests/mrbbc/world_dump/run.sh` runs `scripts/mrbbc-world-dump.rb` on `tests/mrbbc/world_dump/app.rb` and checks:
- the boot's classes, mixins, methods, constants, Struct and reopened builtin class;
- the methods the boot ran;
- that the program stops at its entry;
- the stack, its order, digests and bases, and the removed gem;
- the layer tags of `world.json`;
- that a second program reuses the cached layers;
- a dump at exit, and an entry never called;
- the reflective sites of `tests/mrbbc/world_dump/trace.rb`, at the entry (the boot's calls) and with `--until exit`
  (a site in a block, a splatted `public_send`, and `method(name)`);
- with the bc2cpp world built (`build/bc2cpp/rpg-maker-clone`), that bc2cpp finds each traced site in its own compile,
  and prunes what the traced names leave out only when trusted.

It runs in the mrbbc CI job.

`LLVM_PATHB_WORLD_DUMP=1 tests/bc2cpp/run_llvm_to_pathb.sh` (above) builds a real program from its dump with bc2cpp. It
runs in the `mrbc-rb` CI job.
