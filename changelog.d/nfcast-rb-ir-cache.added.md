nfcast-rb's World: `NFCAST_RB_IR_CACHE=DIR` keeps the compiled IR of each load, so a later process loads the same sources
without running `mrbc_rb` or `mrbbc_lower`. An RPG Maker XP game's 102 script sections load in 2.2 s from the cache
instead of 6.2 s (native `mrbc_rb`).
