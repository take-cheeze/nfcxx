# The world image: a program that starts from the world its boot made

A Ruby program builds its world when it starts. Its top level and class bodies define classes and methods, set constants
and globals, and fill tables. The [world dump](mrbbc-world-dump.md) describes that world. The world image is the world
itself. The boot runs once, at build time, in nfcast-rb. When the entry method starts, the runtime writes the object model
and the heap reachable from it. The compiled program restores that state at its start and calls the entry directly, so it
never runs the boot.

```
game.rb --mrbc_rb, mrbbc_lower--> game.ir --nfcast-rb, until Game#main_loop starts--> game.img
game.ir --QBE or C, + mrbrt.c + driver.c--> game                 MRBBC_WORLD_RESTORE=game.img ./game   (or --embed)
```

For `tests/mrbbc/world_image/heavy.rb`, a boot that builds tables with long loops, the compiled program starts in about
6 ms from its image (69 KB) and in 100 to 140 ms when it runs the boot.

## Taking an image

```sh
bundle exec ruby scripts/mrbbc-world-image.rb game.rb -o game.img --entry 'Game#main_loop' --ir game.ir [--embed game_img.c] [-- ARGS...]
```

The script works in these steps:
1. It compiles and lowers the script, as `scripts/mrbbc-world-dump.rb` does. It takes the same `--gems` and
   `--without-gem` options, and the same `MRBC`, `MRBBC_LOWER` and `NFCAST_RB` tools.
2. It runs the IR in nfcast-rb, interpreted, with `MRBBC_WORLD_IMAGE=game.img` and `MRBBC_WORLD_DUMP_AT=ENTRY`. The
   interpreter reports each start of a method body, with its call's arguments (`mrbbc_world_enter_call`).
3. When the entry starts, the runtime writes the image, and the program ends. The output of the boot is the program's
   own.

The script writes these files:
- `--ir FILE`: the IR the image was taken from. Build the program from that IR. The image names the program's method
  and block numbers (`mrb_mN`, the blocks of `mrbbc_user_yield`), and those numbers belong to that IR.
- `--embed FILE.c`: the image as C data (`mrbbc_world_image`, `mrbbc_world_image_size`). Link it into the program, and
  the program starts from the image with no file to read.

`MRBBC_WORLD_DUMP=FILE` can be set in the same run, and the description is written with the image.

Exit status:
- 0: the image is written.
- 3: the runtime refused the world (see below), and the reason is on stderr.
- 1: the entry was never called, or a step failed.

An entry is named as for the dump: `Owner#name`, `Owner.name`, or `name` for a method of Object.

Images are per value layout. The image records `MRBBC_VALUE`, the pointer size and the runtime's count of builtin classes,
and a program of another layout refuses it. The lowering of another layout is another program, even if its method numbers
happen to agree. nfcast-rb runs layout 8 only. For layouts 4 and 16, the compiled program takes its own image:
1. Lower it with `mrbbc_lower --world-enter`, which makes each method body report its start, with its call, to
   `mrbbc_world_enter_call` first.
2. Run it with `MRBBC_WORLD_IMAGE=FILE MRBBC_WORLD_DUMP_AT=ENTRY`.
3. Restore the image into the program lowered without `--world-enter`. The method and block numbers are the same. In
   layout 8, the compiled taker writes the same bytes as nfcast-rb (the test checks this).

## Restoring

`driver.c`, and `uv_driver.c`, start with `mrbbc_world_start`:
- With `MRBBC_WORLD_RESTORE=FILE`, the program restores that image.
- With an image linked into the program, it restores that one. `MRBBC_WORLD_RESTORE=0` runs the boot instead.
- Otherwise it runs `mrb_irep_0` as before.

To restore, `mrbbc_world_restore` runs under `mrbbc_run`:
1. It reads the image into the fresh runtime.
2. It calls the entry through the program's `mrbbc_user_call`, with the receiver, arguments and block it recorded.
3. The entry's value is the value the driver prints. It is the top level's value when the entry call is the top level's
   last expression.

The top level after the entry call does not run. The image is meant for programs whose entry is their whole life after
the boot, such as a game loop or a server.

A restore that fails is an error with status 1, not a fallback to the boot. The program was asked to run that image, and
it may be one where the boot cannot run. These are failures:
- a malformed or truncated image;
- an image of another layout or version;
- an image of another program. The image records the SHA-256 of the IR it was taken from, and when
  `MRBBC_WORLD_RESTORE_PROGRAM=DIGEST` is set, the restore checks that digest.

Even a damaged image fails cleanly: references are checked by kind and every length is bounded. But like the program
itself, an image is trusted input. A well-formed image can name any method or block number.

### What the restored run does not repeat

- **The boot's output** was printed at build time. The restored run does not print it again. Run normally, the program
  prints the boot's output and then the entry's. The test checks that this equals the image's run followed by the
  restored run.
- **ARGV, ENV and the standard streams** are the restored run's own. A value the boot computed from them is in the image as
  the boot computed it. In the test, `BOOT_ARGS = ARGV.dup` keeps the build's arguments while `ARGV` has the run's. Take
  the image with the input the program will have, as for the dump.
- **`$0`**, the clock, and the random generator are the restored run's.

## What the image holds

The writer starts from these roots:
- the class registry;
- Object, BasicObject and the builtin classes the runtime made;
- the main object;
- the globals;
- the owners of the method numbers;
- the gem layers' hidden constants and guarded names (`mrbbc_gem_hide_const`, `mrbbc_gem_layer`), which the lowered top
  level would set;
- the entry's call.

Each object it reaches is one record, numbered when it is first reached. An object referenced from two places is one
object after the restore (`BOTH = [SHARED, SHARED]` in the test).

| what | how |
|---|---|
| classes and modules | name, key, kind, superclass, includes, prepends and extends; Struct and Data members; their method tables, constants (with `private_constant`), singleton constants and class-level instance variables. Anonymous classes too. |
| methods (`MDef`) | name, method number, arity, keywords, visibility, the fast path; for an alias, its owner; for a run-time accessor, its ivar; for a `define_method`, its block, owner, name and kind. The bodies are the program's compiled functions, so the image holds their numbers, not code. |
| Object, BasicObject, Kernel and the builtin classes | the fresh runtime's own class, given the image's tables (the program's `String#shout`, Encoding's constants, ...) |
| the main object | the fresh runtime's main object, with the image's ivars and singleton methods |
| objects | their class, inline slot count, ivars (in their order), singleton methods (`def obj.x`) and extended modules: plain objects, Struct, Data and exception instances, Set, Mutex and Random objects (whose state is in ivars) |
| String, Array, Hash, Range, Bignum, Complex | their contents, the String's encoding, the Hash's default, default proc, `compare_by_identity` and subclass; a Hash's index is rebuilt when first used |
| Regexp | its source and flags, compiled again |
| blocks, procs, lambdas, Method objects (`Clo`) | the block number, self, and the heap frames it closes over (the class body's frame of a `define_method` block, the top level's frame of a proc), each frame a record of its own; a lambda's arity, a Method's method and owner |
| Integer, Float, Symbol, nil, true, false | values in the record that holds them; a Symbol by its name, interned again |
| the frozen flag and an Array's multi flag | on each record |
| runtime objects | the standard streams, ARGV, ENV and the Encoding objects are the new runtime's (their identity, not their state) |

Names are restored into a pool that is never freed, as the lowered code's static strings are. They are interned again,
and the runtime compares names by symbol after pointer equality, so a restored name and the lowered code's static string
are the same name.

### What is refused

The runtime refuses an image whose world holds something it cannot restore. It refuses when the image is taken, prints
the reason, and exits with status 3. The program can still run its boot. The test checks each refusal with a fixture
(`tests/mrbbc/world_image/refuse/*.rb`).
- A native handle (`GC_FOREIGN`): a Fiber, or a native gem's value.
- A Time or a MatchData.
- An instance of a host class: an IO other than the standard streams, a File, a Dir, a `File::Stat`, a
  `Process::Status`, a Thread.
- A block whose frame is on the C stack. No heap frame holds the frame it points to.
- A boot that drew from or seeded the default random generator (`Kernel#rand`, `srand`, `shuffle` without `random:`).
  Its state would differ. A `Random` object is restored with its state.
- A boot that used `Thread.current` or a fiber-local variable, or ran a child process (`$?`).
- An entry called in a fiber, called with keyword arguments, or that is not a `def` (a `define_method`, an alias or an
  accessor). The restored call is a plain `mrbbc_user_call`.
- A program lowered with `--sym-ids`. Its top level sets the symbol table, which the restored program would not have.
- An entry that is never called. This gives no image (status 1).

### Not restored, by design

- **The identity of frozen string literals.** Under `# frozen_string_literal: true`, a literal site makes one String
  (`mrbbc_str_new_frozen`). A String the boot kept from a literal is restored as an equal frozen String, but the site
  makes another one in the restored run.
- **`$~` and `$!`.** They are transient, and the entry starts with them as the boot left them only by accident.
- **Lookup caches, inline caches and epochs.** They start empty. The restore bumps the method and ivar epochs.
- **The C stack.** The top level's locals that the entry does not receive are gone, as they are for the entry in the
  booted run. A block that closes over them keeps its heap frame.

## The format

The image is binary and starts with a header:
- `MRBBCWI\n`;
- the varints version, value layout, pointer size, and the runtime's count of builtin classes;
- the program's digest and the entry's text, each a string.

After the header come the objects: their count, then one record each (kind, payload length, payload), in the order their
numbers were given. The roots follow the objects:
- the registry;
- Object, BasicObject, the builtin classes and the main object;
- the globals;
- the method owners;
- the static names for computed sends and the gem layers;
- the entry's number, its argument count, self and the arguments, and the block.

The encodings:
- A varint is LEB128, and a signed one is zigzagged.
- A string is its length + 1 (0 for none), then its bytes.
- A value is a tag byte (nil, false, true, Integer, Float, Symbol, or a reference) and its payload.

The reader works in two passes and never trusts a reference's kind:
1. It makes each record's shell, so a reference to a later record has an address.
2. It fills in the contents.

While it reads, the objects are rooted (`world_tab`, in `mark_roots`), so the collector can run between any two
allocations. The test restores under `MRBBC_GC_THRESHOLD=1`.

## Tests

`tests/mrbbc/world_image/run.sh` runs in the mrbbc CI job, after the world dump's test. It checks:
- the image of `app.rb` (classes, mixins, `define_method` with a captured variable, an alias, attr accessors, a run-time
  accessor, singleton methods and a singleton class's attr, a reopened builtin class, constants of literal and object
  values, an Array shared twice, a Bignum, a Range, a Struct class and instance, a block-defined Struct method, globals,
  class-level and object ivars), restored:
  - in nfcast-rb;
  - compiled in layouts 8, 4 and 16;
  - under GC stress;
  - linked into the program;
- that the restored output equals the booted output from the entry on, and that the value is the same;
- that the restored run's ARGV is its own;
- that the two takers write the same bytes in layout 8;
- the restore errors (another layout, damaged, truncated, another program);
- the refusals (`refuse/*.rb`, an entry never called, `--sym-ids`);
- the startup of `heavy.rb`, booted and restored, which it prints.

optcarrot's native route, in the mrbbc-worlds CI job, restores a real program (above).

## A game from its image: optcarrot

optcarrot's native route (`tests/bc2cpp/run_optcarrot.sh` with `SCRIPT_WORLD_BACKEND=mrbbc`,
`bc2cpp/tools/optcarrot_probe/mrbbc_run.rb`) runs the emulator from an image after its booted run:
1. `scripts/mrbbc-world-image.rb` runs the bundle in nfcast-rb until `Optcarrot::NES#run` starts. By then the class bodies
   have run, and `Optcarrot::NES.new` has read the ROM and built the CPU's and the PPU's tables.
2. The image and its IR make a second executable (`ScriptWorldMrbbcBuild.build` with `ir:` and the `--embed` file in
   `extra_c:`).
3. That executable starts at `NES#run`, and its video checksum must be the booted one's. The restore checks the IR's
   digest (`MRBBC_WORLD_RESTORE_PROGRAM`).
4. A one-frame image of the same IR times the start. The same executable boots (`MRBBC_WORLD_RESTORE=0`) and restores,
   and the two must give the same checksum.

The ROM and the frame count are in the image, as the boot read them, so an image serves one ROM and one frame count.
`OPTCARROT_MRBBC_IMAGE=0` leaves this out.

| | |
|---|---|
| the image | 8.8 MB, taken in about 5 s |
| one frame, booted | about 200 ms |
| one frame, from the image | about 75 ms |
| the 180 frames | the same checksum (59662), at about the same frames per second |

Most of the image is the emulator's tables and the ROM. Restoring it allocates and fills every object, which is where the
75 ms goes.

`--embed` writes the bytes as C string literals, not as a list of numbers. A C compiler reads optcarrot's image that way
in under a second, where the list of numbers took 12 s.

## Limits and next steps

- The bc2cpp backend (`bc2cpp`) still lowers every irep and links the boot's code. The method bodies the
  boot alone ran could be left out of a restored program. The world dump's `entered` list names them.
- The image is restored by allocating and filling each object, which costs time in proportion to the heap. An image laid
  out as the heap itself, with static data for read-only objects, would start faster still.
- Fibers, Time values, open files and the default generator's state could be restored one by one, as their state is
  plain. They are refused for now.

A program that takes or restores an image must be lowered with `--no-closed-consts` and `--no-static-const`: a restored
image does not run the constant definitions that fill those globals and slots.
