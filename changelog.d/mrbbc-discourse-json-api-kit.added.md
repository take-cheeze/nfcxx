- mrbbc compiles 26 files of Discourse's `lib/json_api_kit` whole: the `Name` kinds (Data classes with blocks) and the
  `VersionChange` declarations, name changes, converters and existing values (`tests/bc2cpp/mrbbc_discourse_json_api_kit.rb`,
  a Ruby 3.4 reference). The runtime and lowering add `Hash#default_proc=`, Symbol blocks of the String case mappings,
  `respond_to?` of Proc's names, `ScriptError` and `NotImplementedError` as rescuable classes, `Exception#message` as a self
  call, and `call(*args)` of a block value in a program that defines its own `call`.
