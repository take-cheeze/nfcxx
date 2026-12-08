- CPython frontend: async generators (`async for`, `asend`/`athrow`/`aclose`, asyncio's hooks) and `except*`; compiled
  frames are interpreter frames too, so `sys._getframe`, `inspect`, `warnings` (`stacklevel`, and numpy's C warnings),
  `super()`, `locals()` and tracebacks see them as CPython's own; a module that was not compiled in runs on the
  interpreter (`PYC_STRICT=1` refuses it), and `pycc -r` compiles every standard-library module the program can reach.
