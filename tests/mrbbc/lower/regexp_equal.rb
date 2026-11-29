# Regexps are equal when their source and flags are.
[Regexp.new("a", 1) == /a/i, Regexp.new("a") == /a/, /a/ == /a/]
