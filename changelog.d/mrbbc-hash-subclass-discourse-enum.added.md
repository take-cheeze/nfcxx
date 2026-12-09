- mrbbc lowers program subclasses of Hash. An instance is a Hash value that carries its class, so Hash's builtins apply,
  the subclass's methods (including `[]` and `[]=`) take precedence, and `super` in `initialize` is Hash's. With it the pinned
  Discourse `lib/enum.rb`, `lib/notification_levels.rb` and `lib/trust_level.rb` compile whole and unchanged
  (`tests/bc2cpp/mrbbc_discourse_rails.rb`). The runtime also lowers `Hash[...]`, `Hash#update`, `Array#zip` of a Range, Hash or
  Set, and indexing a program class with its own `self.[]`.
