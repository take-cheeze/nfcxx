- scripts/mrbbc-used-builtins.rb: decode compact `mrbbc_garms` 3-byte headers (via `mrbbc_gmetas`) and 8-byte `0xff`
  escape headers introduced by `#3222`, keeping the legacy 7-byte header fallback when `mrbbc_gmetas` is absent.
