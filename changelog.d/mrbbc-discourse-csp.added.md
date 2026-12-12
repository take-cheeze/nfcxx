- mrbbc compiles two production-path Discourse files whole, unchanged: `lib/content_security_policy/default.rb` and
  `builder.rb`, which build every page's Content-Security-Policy (`tests/bc2cpp/mrbbc_discourse_csp.rb`, 31 cases against
  CRuby: the default directives, the strict-dynamic filter, extension normalization and the Rails warnings). Only their
  `require` lines are removed from the native program. The discovery boot (`scripts/discourse-discover.sh`) now runs on
  Ruby 4.0.7 and reproduces the audit's counts.
