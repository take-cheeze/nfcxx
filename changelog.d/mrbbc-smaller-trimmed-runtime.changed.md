- mrbbc: a runtime trimmed by `scripts/mrbbc-used-builtins.rb` drops every builtin the program does not call (the unused codes between
  two used ones stayed, and `--shared-dispatch` programs kept all of `mrbbc_send0`). New `mrbbc_lower` flags for small targets:
  `--literal-respond-to` keeps no method-name strings for a computed `respond_to?`, and `--no-private-names` none for a private
  method's NoMethodError. 58 KB less in the Wio Terminal build.
