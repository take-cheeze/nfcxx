- optcarrot is a native mrbbc world (`tests/bc2cpp/worlds-mrbbc.list`): the mrbc-rb job's native shards compile its closed
  native bundle with mrbbc and the libuv runtime and check the 180-frame `Lan_Master.nes` checksum (59662) against CRuby on
  every bc2cpp change. Every world of `worlds.list` now also runs natively.
