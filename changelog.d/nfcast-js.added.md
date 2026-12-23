- nfcast-js (`lib/ast/js`, `docs/notes/nfcast-js.md`): an embeddable JavaScript interpreter in plain C++17, for
  rpg-maker-clone's RPG Maker MV / MZ engine (which runs on QuickJS today). Bytecode on heap frames: JavaScript calls,
  `f.call` / `f.apply`, getters, setters, `super(...)`, generators and the callbacks of the array methods do not recurse on
  the C stack, and nothing uses C++ exceptions or RTTI. ES5 and most of ES2015-ES2022: classes with fields and private
  members, generators, `async` / `await`, async generators, destructuring, templates, regular expressions (a backtracking
  matcher of its own), Promise, typed arrays and DataView, Map / Set / Symbol / Reflect / JSON, a host API for natives, host
  objects, buffers and pinned values. Not yet: modules, Proxy, BigInt, direct `eval` over local scope, the rarer early
  errors; the weak collections hold their keys strongly. `tests/nfcast-js/run.sh` compares 21 programs with Node.js 22 and checks the host API (also
  32-bit and under the sanitizers); `tests/nfcast-js/test262.py` scores it on test262: 35,482 of 54,110 files (65.6%).
