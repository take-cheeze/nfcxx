- mrbbc compiles five more small Discourse files whole: `RequestTracker::RateLimiters::Stack`, `PlaintextMentions`, `EmailAddressValidator`,
  `SiteSettings::DependencyGraph` and `JsonApiKit::ApiVersion` (`tests/bc2cpp/mrbbc_discourse_rt.rb`; the CRuby reference uses
  the real `tsort` and `date`, the native build stand-ins). The audit note lists the gaps this found.
