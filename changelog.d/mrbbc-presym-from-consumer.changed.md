- mrbbc compat: `mruby_compat` no longer ships rpg-maker-clone's presym table. A program writes its own `nfcx_presym.h`
  with `gen_presym.rb` and puts it on the include path (rpg-maker-clone commits one); without it no name is a presym.
  rpg-maker-clone's engine-unit and SDL backend tests (`run_engine_units.sh`, `run_rgss_audio.sh`, `sdl_backends/`)
  moved to that repository.
