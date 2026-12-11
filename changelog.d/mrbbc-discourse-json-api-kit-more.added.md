- mrbbc compiles 20 more Discourse `JsonApiKit` files whole: the error classes, `Request::ParameterName` and `Fieldsets`,
  `Anchoring`, `Linkage`, removed filters and sorts, `Declarations::Readable`, `RecordUrl` and `Urls`
  (`tests/bc2cpp/mrbbc_discourse_json_api_kit_more.rb`). The runtime adds `raise` of an exception class with its own
  `initialize`, `Hash#compact`, `nil.to_h`, and an `Enumerable` module for `is_a?(Enumerable)` of the builtin collections.
