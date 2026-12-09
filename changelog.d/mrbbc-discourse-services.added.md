- mrbbc compiles the pinned Discourse `TopMenu`, `ThemeMetadata`, `Acl::Permissions`, `Onebox::DomainChecker`,
  `MarkdownEndpoint::EmojiConverter` and `TruncateLogsFormatter` whole and unchanged (`tests/bc2cpp/mrbbc_discourse_services.rb`,
  5 groups compared with CRuby). The lowering adds `Regexp.last_match` and `last_match(n)`. `respond_to?` answers an object's
  singleton methods, and answers false for a builtin name outside Object's, Kernel's and BasicObject's on an instance of a
  plain program class (`mrbbc_object_names.inc`, from `scripts/mrbbc-object-names.rb`) instead of refusing it.
