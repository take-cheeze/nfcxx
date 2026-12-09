- bc2cpp classifies its own checks: `bc2cpp/scripts/bc2cpp/check_registry.rb` audits `checks.list` against
  `check_policy.yml` in the `checks` job, instead of rpg-maker-clone's registry at `rpg_pin`, so adding a check no
  longer needs an rpg-maker-clone policy commit or a pin bump. 37 host checks only rpg-maker-clone's CI ran are now
  in `checks.list`.
