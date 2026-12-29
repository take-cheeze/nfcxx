- mrbrt: guard the world-dump serializer and reflection-site tracer (`mrbbc_world_dump`, `mrbbc_world_site`,
  `mrbbc_world_dump_setup`, `world_consts`, `world_defs`, `world_sites_out`) behind `MRBBC_NO_WORLD_DUMP` (defaulting to
  `MRBBC_SMALL_SYMBOLS`, so bare-metal/Wio drops them automatically while hosted builds keep them unless
  `-DMRBBC_NO_WORLD_DUMP=1` is passed).
