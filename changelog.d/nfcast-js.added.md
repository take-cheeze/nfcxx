- nfcast-js (`lib/ast/js`, `docs/notes/nfcast-js.md`): an embeddable interpreter for a JavaScript subset in plain C++17, for
  rpg-maker-clone's RPG Maker MV / MZ engine (which runs on QuickJS today). Bytecode on heap frames: JavaScript calls,
  `f.call` / `f.apply`, getters, setters, `super(...)`, callbacks of the array methods and user iterators do not recurse on
  the C stack, and nothing uses C++ exceptions or RTTI. ES5 with the ES2015+ MZ uses (classes, arrows, `let` / `const`,
  templates, destructuring, spread, `for-of`, `?.`, `??`), Object / Function / Array / String / Number / Math / JSON / Map /
  Set / Symbol / the errors, a host API for natives, host objects and pinned values. First milestone: no regular expressions,
  generators, promises, typed arrays or modules yet. `tests/nfcast-js/run.sh` compares programs with Node.js 22 and checks
  the host API, also 32-bit and under the sanitizers.
