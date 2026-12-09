- mrbbc compiles 24 of the pinned Discourse site-setting validators (`lib/validators/*.rb`) whole and unchanged
  (`tests/bc2cpp/mrbbc_discourse_validators.rb`, 7 groups, compared with CRuby in three layouts with default and stress GC),
  with SiteSetting, I18n and CategoriesController fixtures and the ActiveSupport stand-in. The runtime adds
  `String#[](regexp)` and `String#[](regexp, n)`, and the `RegexpError` class for `rescue RegexpError`.
