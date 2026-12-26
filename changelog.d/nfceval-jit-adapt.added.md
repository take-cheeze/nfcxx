- nfceval: an opt-in adaptive mode of the jit route (`Engine::set_jit_adapt(period, size)`, `NFCEVAL_JIT_ADAPT=1`; `jit_tiered()`): the
  snippet's functions count their entries and loop rounds, and a hot one is compiled again by `pathb_jit_tier` with small callees and the
  one callee of a call through a pointer inlined. It pays for snippets that call through a function pointer, a virtual function or a
  `std::function` (14% to 40% of the instructions of such a loop) and for nothing else, as Path B has inlined the rest before the JIT sees
  the IL. A further `eval` of a loaded snippet no longer generates and hashes its source (53 thousand instructions down to 3.4 thousand,
  3.6 us to 0.25 us, for a small one). `tests/eval/bench_adapt.cpp`, `tests/eval/run.sh`, `docs/notes/eval.md` ("Adaptive", "Redefining a function").
