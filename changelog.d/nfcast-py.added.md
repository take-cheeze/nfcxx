- nfcast-py (`lib/ast/py`, `docs/notes/nfcast-py.md`): an embeddable interpreter for a Python 3 subset in plain C++17, for
  rpg-maker-clone's Ren'Py interpreter. Bytecode runs on heap frames, so a host function can suspend the whole Python call
  chain (loops, nested calls, generators, `try`/`finally`) and the host resumes it with a value, throws into it or abandons it,
  with no threads, ucontext, setjmp or C++ exceptions. Generators (send/throw/close, `yield from`), closures, comprehensions,
  exceptions with chaining, classes with single inheritance and dunders, `with`, f-strings and the common built-ins; dropped
  generators are closed in CPython's order. `tests/nfcast-py/run.sh` compares programs with CPython 3.14 and checks the host API.
