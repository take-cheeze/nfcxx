- mrbrt: guard the world-image writer and restorer (`world_image_write`, `world_restore_main`, `mrbbc_world_restore`,
  `mrbbc_world_start`) behind `MRBBC_NO_WORLD_IMAGE` (defaulting to `MRBBC_SMALL_SYMBOLS`, so bare-metal/Wio drops them
  automatically while hosted builds keep them unless `-DMRBBC_NO_WORLD_IMAGE=1` is passed).
