- bc2cpp's checks of rpg-maker-clone's own closed build (`frames_only`, `frame_free_raise`, `rom_method_tables`,
  `vm_bytecode_free`, `vm_free_inventory`, `vm_unreachable`, `cross_unit_row`, `class_body_left_ops`), its engine
  reports (`refusal_census`, `self_send_census`, `declarations_duplicates`) and `tests/bc2cpp/mrbbc_rpg_census.rb`
  moved to rpg-maker-clone's `scripts/bc2cpp-rpg/`, which runs them.
