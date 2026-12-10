- mrbbc compiles twelve more small Discourse files whole: `FallbackLocaleList`, `EnforceHostname`,
  `TrackViewSessionIdInjector`, `Compression::Pipeline`, `SiteSettings::HiddenProvider`, `DiscourseMcp::OutputSchema`,
  `Onebox::Mixins::GithubBody`, `GroupLookup`, `NestedReplies.walk_ancestors`, `DiskSpace`, `EnsureMagic` and `Pbkdf2`
  (`tests/bc2cpp/mrbbc_discourse_app_more.rb`). The runtime runs a module's `included` and `extended` hooks and adds
  `unpack` of `H` and `h`.
