- mrbbc runtime: `-DMRBBC_NO_SYM_CACHE`, `-DMRBBC_NO_GVAR_CACHE` and `-DMRBBC_NO_IVAR_CACHE` remove the symbol, global
  variable and instance variable lookup caches (about 3 KB of static RAM at 32 entries on a microcontroller). A miss
  walks the lists as before; the lookup cost measured no change on the desktop benchmarks.
