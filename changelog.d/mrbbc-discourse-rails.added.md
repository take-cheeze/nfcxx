- mrbbc compiles the pinned Discourse `lib/image_sizer.rb` and `lib/slug.rb` whole and unchanged
  (`tests/bc2cpp/mrbbc_discourse_rails.rb`, 52 cases). Their Rails dependencies come from `active_support_prelude.rb`, a
  stand-in for the ActiveSupport 8.1 core extensions (`blank?`, `present?`, `presence`, `truncate`, `parameterize`,
  `extract_options!`), and from SiteSetting, I18n, Emoji and CGI fixtures. `--activesupport` checks the stand-in against the
  real gems. The runtime lowers `String#ascii_only?`.
