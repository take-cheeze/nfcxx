nfcast-rb's World: `NFCAST_RB_WORLD_TIER=background` (or `sync`) compiles loaded modules with nfcast-rb's compiled tier,
so sources loaded at run time (a game's scripts) can run compiled. Method-heavy code runs about 9 to 30 times faster than
interpreted from the cache. Off by default, as it runs QBE and a C compiler.
