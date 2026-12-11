- mrbbc compiles Discourse's `ThemeSettingsManager` and its bool, enum, float, integer, string, icon, list and upload
  setting types whole (`tests/bc2cpp/mrbbc_discourse_theme_settings.rb`). The runtime adds `Symbol#downcase`, `#upcase`,
  `#capitalize` and `#swapcase`.
