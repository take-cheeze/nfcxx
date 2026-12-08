- CPython frontend: `numpy.random` with NumPy's exact streams — the legacy `np.random.*` functions (MT19937) and
  `np.random.default_rng` (PCG64 with SeedSequence, ziggurat normals) for uniform, normal and integer draws, `choice`,
  `shuffle` and `permutation` (`tests/cpython/runtime/pyrandom.c`, `tests/cpython/lower/np_random.py`).
