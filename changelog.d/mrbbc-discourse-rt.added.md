- mrbbc compiles four more small Discourse files whole: `RequestTracker::RateLimiters::Stack`, `EmailAddressValidator`,
  `SiteSettings::DependencyGraph` and `JsonApiKit::ApiVersion` (`tests/bc2cpp/mrbbc_discourse_rt.rb`; the CRuby reference uses
  the real `tsort` and `date`, the native build stand-ins). The audit note lists the two gaps this found and left open.
