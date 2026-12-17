- **The conservative pool's cells can be 8 bytes (`-DMRBBC_POOL_GRAN=8`), and a program can take a block from its free cells.**
  A cell was a multiple of 16 bytes, so an object of 8 + 8n bytes wasted 8 bytes about half the time (4 to 5 KB of a
  microcontroller's 150 KB heap). `-DMRBBC_POOL_SMALL=N` sets the biggest pooled object (default 512). When malloc has no
  room, `mrbbc_pool_native_alloc` / `mrbbc_pool_native_free` give a program's own small allocation one of the free cells
  between live objects; `mrbbc_pool_stats` reports those cells for a heap probe.
