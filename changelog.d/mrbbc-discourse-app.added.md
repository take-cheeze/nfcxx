- mrbbc compiles ten more small Discourse files whole: `Wizard::Field`, `NavigationDestination`, `DiscourseEvent`,
  `ConfigurableUrls`, `Onebox::Movie`, `EmailBackupToken`, `I18nInterpolationKeysFinder`, `RouteFormat`,
  `SecondFactor::BadChallenge` and `Acl::MixedTargetError` (`tests/bc2cpp/mrbbc_discourse_app.rb`). The runtime and
  lowering add `new` with arguments and a block for program classes, `Regexp.union` and `Regexp.escape`, and `puts` of a
  class.
