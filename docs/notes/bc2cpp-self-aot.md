# bc2cpp compiling itself

`scripts/setup-bc2cpp-self.sh` implements this pipeline:

1. Build the bootstrap mruby runtime and its native `mrbc`.
2. Run bc2cpp under **CRuby 4 with YJIT** on its own baked Ruby source graph.
3. Build the emitted C++ and its mruby runtime with **nfcxx** (gcc backend by default).
4. Install those translated methods after loading the same source graph, then run bc2cpp.

The bytecode runner (`scripts/setup-bc2cpp.sh`) runs the compiler's baked bytecode without installing self-generated
C++. `scripts/bc2cpp-legacy` runs this image instead when it is built and fresh, and the bytecode runner otherwise
([Default route](#default-route)).
As with other bc2cpp programs, methods using unsupported constructs retain their bytecode implementation. The
initial image translates 4,387 methods and leaves 802 on the VM; this is not a claim that every instruction is AOT.

## Build and run

The EDG toolchain must be available (`scripts/setup-edg.sh`). The host needs CRuby 4 with YJIT, Prism 1.9 and RBS 4;
the repository Gemfile provides the host gems. The script fetches the pinned test world unless
`BC2CPP_WORLD_ROOT` or `BC2CPP_RPG_DIR` selects an existing checkout.

```sh
BC2CPP_HOST_RUBY=/path/to/ruby4 scripts/setup-bc2cpp-self.sh
BC2CPP_HOST_RUBY=/path/to/ruby4 scripts/bc2cpp-self --annotated program.rb
```

Supply the input program's closed-world environment (`BC2CPP_BUILD_NAME`, `BC2CPP_BUILD_GEMS`, `NATIVE_SRCS`,
`FOREIGN_RUBY_SRCS`) as with the ordinary compiler. The wrapper sets the native mrbc fallback and the wrapper
used by baked subprocess tools.

The executable path is printed on stdout; progress goes to stderr and detailed logs stay in the build directory.
`BC2CPP_SELF_BUILD_DIR` defaults to `build/bc2cpp-self`; `BC2CPP_SELF_SHARDS` defaults to 16;
`BC2CPP_BUILD_JOBS` defaults to 8; `BC2CPP_SELF_CXX` defaults to this repository's `nfcxx`.
Use separate build directories when changing the C++ compiler, backend or ABI flags.
The native builds use Rake's multitask mode so independent prerequisites actually run concurrently;
the job count is the number of those workers (Rake gets `-j` one higher, as its `-j N` runs N - 1 pool threads), and
the bundled Onigmo's `make` gets the same count. Changing `BC2CPP_BUILD_JOBS` reuses the generated C++ instead of
rerunning the Ruby self-compiler. The generation runs with Ruby's heaps started at about their final size (the
`RUBY_GC_*` settings in `build.rb`, which the caller's own `RUBY_GC_*` override, recorded under `gc` in
`generation/host.json`); they change no output, so they are not part of the generation's cache key.
[Where the step's time goes](bc2cpp-self-performance.md#self-build-step-time) has the phases measured on 4 cores.

Generation is cached by the host Ruby version, the Prism and RBS versions, source and header contents (and every bc2cpp
tool source), configured runtime defines, the explicit self-build settings, and the interpreter and front-end variables
the generator inherits (`RUBYOPT`, `NFCXX_AST_DUMP`, `LIBCLANG_EDG_CPFE`); `docs/notes/bc2cpp-cache-keys.md` has the
audit. The input program's owner filters and optimization controls are isolated from self-generation.
Identical generated files retain their timestamps so warm setup does not rebuild every translation unit.
Self-generation supplies the runtime manifest through `BC2CPP_LINKED_NATIVE_SRCS` and `BC2CPP_LINKED_RUBY_SRCS`:
these definite linked sources supplement the closed world's gem-directory inventory, including generated Prism
accessors. They are separate from the broader analysis lists `NATIVE_SRCS` and `FOREIGN_RUBY_SRCS`, which may
include alternative core implementations. The input program's linked-source settings are isolated from this manifest.
`generation/host.json` records the actual Ruby version, YJIT state and inputs. `generation/coverage.json` records
translated methods and the exact fallback reasons. Its `methods` array has one object per translated method, with
`entry`, `owner`, `name`, `tier` (the `--shard-cold-opt` level when the method is in a cold shard, else `"default"`)
and `compile_seconds` (set when the generation ran with `BC2CPP_PROFILE_TIMINGS=1`, else `null`). The same objects
are the `== compiled method report ==` section of `generation.log`, written by bc2cpp at exit. Self-generation passes
no shard tier, so its tiers are `"default"`. `compile_seconds` includes the probes each method's compilation runs.

Generation reuses a guarded cleanliness answer only at an empty probe stack with unchanged unconditional
cleanliness facts. Reuse preserves the guard signal, and forgetting layout-dependent probe code also forgets
these answers. Nested probes continue to use their existing context-sensitive rules. For diagnostic comparisons,
`BC2CPP_PROBE_ROOT_CACHE=0` disables this reuse in a direct compiler invocation.

Native builds also [split oversized owners across shards](bc2cpp-owner-shards.md), so the large `CodeGen` class
does not leave one compiler process running after all other shard workers finish. Explicit hot-owner pins retain
their existing placement.

[Measured bottlenecks and results](bc2cpp-self-performance.md) separate Ruby generation, native build balance
and compiled-compiler runtime checks.

## Default route

`scripts/bc2cpp-legacy` picks its executable with `BC2CPP_RUNNER`, as the nfcxx driver picks its compiled helpers
(`scripts/nfcxx-mrbbc.rb`):

| `BC2CPP_RUNNER` | Runs |
| --- | --- |
| `auto` (default) | this image when it is built and fresh, else the bytecode runner (rebuilt by `scripts/setup-bc2cpp.sh` as before) |
| `bytecode` | the bytecode runner |
| `self` | this image; exits with status 2 and the reason when it is missing, stale or cannot honor the caller's settings |

`scripts/bc2cpp-legacy` never builds the image (that needs CRuby 4); build it with `scripts/setup-bc2cpp-self.sh`, which leaves
`scripts/bc2cpp-self` as before (build, then run). In the self route the image's own native `mrbc` is the `MRBC`
fallback, `BC2CPP_MRUBY` is the image, and the closed-world variables pass through unchanged, as in
`scripts/bc2cpp-self`; a caller's `MRBC` wins in both routes.

**The stale rule.** `build.rb` withdraws `BUILD/image.json` when it starts and writes it once the image has linked. The
stamp holds the generation fingerprint the image was built from, the world (real path), the nfcxx backend, the two
executables, and every input file with its SHA-256, size and mtime. The inputs are the files the generation fingerprint
digests (the baked compiler closure, every bc2cpp tool source, the runtime's native, Ruby and header files;
[the cache-key audit](bc2cpp-cache-keys.md)), the originals of the sources baked into the image as bytecode (the build's
`mruby-bc2cpp-sources/baked/index`, some of them in the world), the host gems' `mrbgem.rake` and `build_config.rb`,
and `tools/self_compile`. The image is fresh when:

- `image.json` exists in the selected build directory (`BC2CPP_SELF_BUILD_DIR`, default `build/bc2cpp-self`) with
  this format, and its fingerprint equals both `generation/fingerprint` and `generation/host.json`'s (so a generation
  that ran without a successful link, or a half-written build, is not fresh);
- both executables exist;
- the world (`BC2CPP_WORLD_ROOT`, else `BC2CPP_RPG_DIR`, else the pinned checkout) is the one it was built for;
- every input exists with the recorded size and mtime, or else with the recorded SHA-256 (a touch alone does not
  make it stale).

The check (`bc2cpp/tools/self_compile/image.rb route`) runs under any CRuby without gems, takes about 40 ms with no
image, and is a stat per input when fresh. It does not recompute the generation fingerprint: the toolchain versions
and the bootstrap manifest need CRuby 4 and an mruby build. So a different host Ruby, Prism or RBS does not make
the image stale here: the image still translates the current sources, and the next `setup-bc2cpp-self.sh`
regenerates it under that key.

**What auto leaves on the bytecode runner.** Settings the image cannot honor: the report and trace variables and
`BC2CPP_STRICT_KEYS=0` (see [Installation boundaries](#installation-boundaries)), the bytecode build's own selectors
(`BC2CPP_RUNNER_CXX`, `BC2CPP_RUNNER_BUILD_DIR`) and an `NFCXX_BACKEND` other than the image's. `self` refuses those
with the setting named. A stale image is reported on stderr in one line (quiet with `BC2CPP_RUNNER=bytecode`); a
checkout that never built one is silent, so it behaves exactly as before. `tests/bc2cpp/runner_route.rb` checks
the routes and every stale case against a stub image; the `self-aot` CI job also checks that the image it just built
is the one `scripts/bc2cpp-legacy` picks.

**Measured (December 8, 2026; 4-core Linux x86-64 shared with other jobs, CRuby 4.0.6 + YJIT, nfcxx gcc backend,
`BC2CPP_BUILD_JOBS=4`).** The image translated 6,584 methods and left 76 on the VM. Through `scripts/bc2cpp-legacy`, both
generations of two script worlds (`pathb_wgsl_emit`, `pathb_ir_opt`: the full scan and the `ONLY_OWNERS` run) were
byte-identical across CRuby, `BC2CPP_RUNNER=bytecode` and `BC2CPP_RUNNER=self`: stdout and every
`OUT_DIR/<OUT_SYMBOL>*` file (C++ shards, headers, unit list, bytecode). Compile time of the `pathb_ir_opt` scan
(25 sources, 3.98 MB of C++), three alternating runs each, medians: bytecode route 74.7 s, self route 82.5 s, CRuby
4.0.6 (no YJIT) 20.5 s. The logged phases were within a few percent of each other (method compilation 34.1 s against
35.6 s; the image's startup with `register_compiled` 4.0 s against 3.5 s); so on this host the image is not faster
than the bytecode runner, and auto chooses it for coverage of the translated compiler, not for speed. The route
check costs about 40 ms; the bytecode route's no-op setup about 2 s. Rebuilding the image after a one-file tool change
took 678 to 1,054 s (generation reruns, most shards rebuild); the bytecode runner rebuilt in 70 s. Any edit under
`bc2cpp/tools` therefore puts auto back on the bytecode runner until the image is rebuilt.

## Validation

With a full pinned-world checkout selected, the integration check compares generated C++ and bytecode against CRuby,
builds the result with nfcxx, and compares interpreted and compiled arithmetic, Unicode, binary strings, exception
handling and executable-file checks. It also requires that translated compiler entry points actually ran:

```sh
runner=$(scripts/setup-bc2cpp-self.sh)
MRBC=build/bc2cpp-self/bootstrap/bc2cpp-runner/bin/mrbc \
  BC2CPP_MRUBY_RUNNER="$runner" BC2CPP_REQUIRE_SELF_AOT=1 \
  BC2CPP_RUNNER_MRBC_MODE=verify CXX="$PWD/nfcxx" NFCXX_BACKEND=gcc \
  ruby --yjit tests/bc2cpp/runner_generation.rb
```

`BC2CPP_SELF_STATS=1` enables optional entry counts. A bytecode-only runner cannot satisfy this check. The
counter covers generated entry wrappers; direct calls between translated implementations need not increment it.

The quick `ruby tests/bc2cpp/self_compile.rb` check runs in ordinary CI. A workflow dispatch of `ci.yml` with
`self_aot=true` runs the complete CRuby 4 + YJIT / nfcxx build and integration check and uploads its logs and metadata.

## Installation boundaries

The image loads its definitions before replacing methods. Objects created during that load retain Ruby ivar
storage: self builds disable embedded layouts rather than changing the representation of live objects. Registration
does not rerun top-level or class bodies. Normal program builds keep their existing embedding behavior.

Report/trace modules omitted from the fixed compiler graph and `BC2CPP_STRICT_KEYS=0` (which aliases compiler classes
to core classes) are rejected by the self image. Use the bootstrap runner for those modes.

Self-generation uses the Ruby RITE emitter: the pinned native mrbc hits a jump-offset limit on the combined compiler
source graph. Individual baked files and unsupported emitter inputs still use the native mrbc. An important regression
found by strict self verification was loss of NUL bytes in ordinary string literals; generated pool strings now use the
C++ literal's array length instead of `strlen`, preserving the bytecode emitter's binary record terminators.
