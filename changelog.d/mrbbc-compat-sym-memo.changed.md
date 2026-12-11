mrbbc's mruby compat layer: `mrb_symbol` remembers the ids of the last runtime symbols it converted (32 slots, keyed by
the runtime's symbol index). It compared the name with every presym name on each call, and natives convert the same few
symbols over and over: rpg-maker-clone's LCF schema reads (`LCF.rom_get`) were 1.5% of its desktop build's CPU in that scan.
