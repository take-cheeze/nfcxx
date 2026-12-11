- mrbbc: a top-level constant read names the top-level class (or the core class) of that name, not a nested class with the
  same last name (`Enum` beside `ThemeSettingsManager::Enum`). `tests/mrbbc/lower/run.sh` keeps the emitters out of
  `MRBBC_GC_THRESHOLD` stress.
