- mrbbc compiles six more Discourse site-setting validators whole (30 in all): `AllowedIframesValidator` and
  `CspScriptSrcValidator` (`it` blocks), `CssColorValidator`, `VideoConversionEnabledValidator`,
  `RandomUsernameWordListValidator` and `AllowUncategorizedTopicsValidator`, with Category and UserNameSuggester fixtures.
  `tests/bc2cpp/mrbbc_discourse_validators.rb` now needs a Ruby 3.4 or newer reference.
