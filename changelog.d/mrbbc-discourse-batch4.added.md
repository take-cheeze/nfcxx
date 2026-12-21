- mrbbc compiles six more small Discourse files whole: `XmlCleaner`, `Email::Poller`, `AdminDashboard::Reports::ResolvedReport`,
  `SeedData::AdminDashboardSections`, `JsonApiKit::Adapter::Definition` and `ThemeStore::DirectoryImporter`
  (`tests/bc2cpp/mrbbc_discourse_batch4.rb`). `Dir.glob(pattern, base: dir)` and `/.../u` regexp literals are lowered.
